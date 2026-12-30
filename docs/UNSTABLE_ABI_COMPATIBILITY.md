# 不稳定 ABI 兼容性说明

本文说明本插件使用的非公开内核接口、运行时兼容检查、失败后的行为，以及移植到新版 macOS 时需要的验证步骤。适用平台是 x86_64、4 KiB 页的macOS 14 Sonoma 至 macOS 26 Tahoe（Darwin 23–25）。

这里的不稳定 ABI 不只指私有函数符号，还包括函数入口形态、参数结构、Boot Kernel Collection 的文件结构、进程对象的生命周期，以及`IOBluetoothFamily` 发布到 IORegistry 的对象模型。

## 兼容原则

1. **不把私有接口当作稳定 API。** 仅允许使用经过目标 XNU 源码、Boot KC和真机验证的接口；`-apfsverifybeta` 只越过 Lilu 的版本声明检查，不会绕过插件自己的内核主版本门禁。
2. **先确认，再介入。** 符号缺失、地址异常、函数入口不认识、对象结构不符合预期或读取不完整时，不安装对应 hook，也不执行重启。
3. **功能相互隔离。** APFS/code-sign hook 和 bluetoothd watchdog 独立初始化。watchdog 所需符号不可用时，只禁用 watchdog；APFS 页面规避继续按自己的检查结果运行。反过来，APFS hook 安装失败不会启动watchdog 的弱替代路径。
4. **原始路径保持安全透传。** APFS 页面路径在运行时发现标识不一致、缓冲区超限、flags 不认识或分配失败时，把未修改参数交给原始校验器。这与安装阶段“不确定就不挂接”是不同的安全方向。
5. **禁止猜测式信号。** Watchdog 只有确认目标进程引用、页脚数值和“无活动连接”三项都可信时才发送 `SIGKILL`；任何未知状态都不会退化成按 PID 搜索或按名称强杀。
6. **不直接解引用私有进程结构。** `proc_t` 和 `task_t` 始终作为不透明对象保存和传递，不根据某个 macOS 版本的 `struct proc` 偏移读字段。
7. **不 panic 探测。** 符号解析和内存读取均使用非致命路径；失败只影响对应功能并发布诊断。

## 接口清单与回退

| 不稳定接口 | 当前用途 | 兼容检查 | 失败后的行为 |
| --- | --- | --- | --- |
| `_cs_validate_page` | 挂接代码签名页验证 | 符号解析、入口分类、镜像范围 | 不安装 code-sign hook；状态为未找到符号/不安全入口/安装失败 |
| `_apfs_vnop_verify` | 在私有副本中恢复补丁页后调用原校验器 | Boot KC 解析、APFS 映像范围、入口分类、已保留符号、主版本分支 | 不安装 APFS hook；状态中记录原因，页面跟踪仍可使用 |
| `apfs_vnop_verify` 参数 ABI | 区分 Sonoma/Sequoia 72 字节与 Tahoe 80 字节布局 | Darwin 主版本、编译期 `sizeof/offsetof` 断言 | 未支持版本不安装 APFS hook |
| Boot KC fileset 与符号表 | 在符号被释放前解析 `_apfs_vnop_verify` | Mach-O 魔数、command 边界、段范围、符号类型、可执行段 | 返回具体 `KCSymbolResult`，不继续调用未知地址 |
| `proc_task` | 从已跟踪的 `proc_t` 取得 `task_t` | Bluetooth kext 加载回调中运行时解析、内核版本范围、高半区地址检查 | 任一私有进程符号不可用即禁用 watchdog |
| `get_task_phys_footprint` | 读取 physical footprint | 同上；返回值必须为合理字节数 | 数值异常视为 footprint unknown，不重启 |
| `psignal` | 对已跟踪 `proc_t` 发送 `SIGKILL` | 同上；调用时再次检查 generation 与退出状态 | 不调用替代的 PID 信号路径 |
| `proc_iterate` | KAUTH 注册后发现已经运行的 `bluetoothd` | 私有函数指针签名、`PROC_ALLPROCLIST` / `PROC_NOWAITTRANS` 参数及回调返回约定；仅在 120 秒宽限期后的 watchdog worker 调用 | 符号不可用时禁用 watchdog；不按 PID 猜测或弱化为无进程扫描模式 |
| `KAUTH_FILEOP_EXEC` | 在 `bluetoothd` 执行时记录 PID/generation | scope 注册结果、XNU 提供的路径精确匹配 | 监听器注册失败即禁用 watchdog；不按进程名轮询猜测 |
| `IOBluetoothDevice` IORegistry 模型 | 判断是否存在活动蓝牙连接 | 类名、属性类型、完整伪串口签名、迭代完整性 | 任何不完整或陌生结构均视为 unknown，阻止重启 |
| `com.apple.bluetoothd` 的 `KeepAlive` | `SIGKILL` 后重新拉起 | 不依赖私有调用；由 launchd 配置决定 | 若布局改变，进程不会主动由 kext 重新创建 |

## 1. Hook 入口与 APFS 参数布局

### 入口形态

`_cs_validate_page` 和 `_apfs_vnop_verify` 都是内部内核函数。插件不假设函数体大小固定，只接受以下入口：

- 干净的 x86_64 帧指针序言 `55 48 89 E5`；
- Lilu 可继续串联的长跳转或中跳转 `FF 25`；
- 已存在的短跳转 `E9` 和未知入口一律拒绝。

序言后的压栈和栈帧指令允许随构建变化，Lilu 会在生成 trampoline 前重新反汇编完整指令。反汇编或路由失败时，hook 不安装。该策略避免按具体内核构建号维护脆弱的函数签名表，但仍要求目标函数保留可识别的帧指针入口。

### 参数结构

`APFSVerifyArgs.hpp` 在编译期固定两个布局：

- Sonoma/Sequoia：`VerifyArgsBase`，9 个字段，72 字节；
- Tahoe：`VerifyArgsTahoe`，在尾部追加 `verifyKind`，80 字节。

运行期只按 Darwin 主版本选择布局，不在未知版本上尝试“按最大结构读取”。相关字段偏移均有 `static_assert`。如果后续系统改变字段顺序、基础宽度或调用约定，必须新增明确的布局类型和分支，然后更新版本门禁与 ABI 测试；不能只修改现有结构的大小。

### 校验 flags

APFS 校验只处理已经验证为文件数据缓冲区的 flags：

- `0`；
- `WITH_CONTEXT`；
- `WITH_CONTEXT | CONTEXT_FREE`。

Tahoe 的预计算校验路径及任何未知组合都原样透传。原始缓冲区不会被修改；需要恢复时只改由 `IOMalloc` 分配的私有副本，并重新调用原校验器。

## 2. Boot Kernel Collection 符号解析

`APFSVerifyKCSymbol.hpp` 直接读取运行中的 Boot KC，而不是把地址写死在源码中。解析过程检查：

- Mach-O 64 位和 fileset 类型；
- load command 数量、大小与累计偏移，拒绝溢出和越界；
- 目标 bundle ID 的 fileset entry；
- kext Mach-O 头与 `__LINKEDIT`；
- `LC_SYMTAB` 的符号表和字符串表范围；
- 忽略 stab 项，只接受已定义 section 符号；
- 最终地址必须位于该 kext 的可执行段。

任一条件失败都会返回 `InvalidHeader`、`MissingFilesetEntry`、`InvalidKextEntry`、`MissingSymbolTable`、`InvalidSymbolTable`、`MissingSymbol` 或 `InvalidSymbolAddress`，调用者不会把部分解析结果当作有效地址。

## 3. Watchdog 私有进程接口

Watchdog 不再在早期 `patcherLoaded` 回调中初始化。插件通过 Lilu 的
`IOBluetoothFamily` kext-load callback 解析私有符号并安排一个 120 秒延迟的
bootstrap call；之后才由低优先级 worker 注册 KAUTH 和分配周期 worker。符号
通过 `solveSymbol` 动态取得：

```text
task_t   proc_task(proc_t);
uint64_t get_task_phys_footprint(task_t);
void     psignal(proc_t, int);
void     proc_iterate(unsigned int, proc_iterate_fn_t, void *,
                      proc_iterate_fn_t, void *);
```

函数地址必须在 x86_64 内核高半区。当前实现没有读取任何私有结构字段，因此不依赖 `proc` 或 `task` 的字段偏移。`proc_iterate` 使用 XNU 内部的 `PROC_ALLPROCLIST` 与 `PROC_NOWAITTRANS` 标志，并只在 worker 中调用；其符号、签名和回调返回约定必须针对 Sonoma、Sequoia、Tahoe 的实际 XNU/KDK 与目标内核导出表逐一验证。任何一项无法验证时，watchdog 必须保持禁用。`proc_task` 在 Tahoe 的公开头文件中可能不再声明，但实现中仍存在；移植时应同时检查公开头文件、内部实现和实际导出符号，不能只看其中一项。

### 进程身份

`kauth_authorize_fileop` 会先用 `vn_getpath` 解析 vnode，并在 `arg1` 传入该内核路径。`KAUTH_FILEOP_EXEC` 回调直接比较 `arg1` 与 `/usr/sbin/bluetoothd` 或 `/private/usr/sbin/bluetoothd`，不再二次解析 vnode，也不在 exec 上下文执行可能阻塞或重入的操作。

确认路径后：

1. 回调仅用 `proc_selfpid()` 取得 PID；
2. 通过无锁 CAS 将一个 64 位 token 更新为“新 generation + PID”，不取 process/task 引用、不调用 IOLock、不调度发布线程；
3. KAUTH 注册完成后，worker 通过 `proc_iterate(PROC_ALLPROCLIST | PROC_NOWAITTRANS, ...)` 执行一次初始扫描。若发现已运行的 `bluetoothd`，只在 token 仍为空时写入 generation 1；如果并发 EXEC 回调已经更新 token，扫描不会覆盖它。后续 watchdog 线程发现 generation 变化后，才调用 `proc_find()`、核对 `proc_best_name()`、调用私有 `proc_task` 并取得 task 引用；
4. generation 再次变化或进程退出时，watchdog 线程释放上一个进程和 task 的引用。首次采样在 120 秒启动宽限期后进行，后续间隔为 5 分钟。

发信号时再次确认当前 token generation 未变化，然后直接对保存的 `proc_t` 调用 `psignal`，不通过 PID 重新查找。因此即使旧 PID 已被其他进程复用，信号也不会转向新进程。每个 generation 最多请求一次信号，随后等待 launchd 启动新的 `bluetoothd` 执行事件。

### 数值检查

`get_task_phys_footprint` 返回字节。插件要求连续两次采样：

- 都严格大于 `51200 * 1024` 字节；
- IORegistry 连接守卫均为“确定无连接”；
- 进程 generation 没有变化。

返回值超过 1 PiB（包括最高位被异常置位的值）时，按 unknown 处理并清零确认进度。进程退出、task 为空、footprint 无法读取、generation 变化或连接状态未知，也会清零确认进度。

## 4. IOBluetoothFamily 的 IORegistry 模型

`IOBluetoothDevice` 的类名和属性没有稳定 ABI 文档，因此这里采用白名单分类，而不是“没看到熟悉的属性就当作空闲”。

当前只在 macOS 15.8.5 的 `IOBluetoothFamily` 上确认了以下行为：

- 活动连接会产生已注册的 `IOBluetoothDevice` 节点；
- 已配对但未连接的设备不在该活动节点列表中；
- 系统会发布内部 incoming-serial 伪设备，也可能带有 `ConnectionHandle`。

分类规则位于 `APFSVerifyWatchdog.hpp`：

1. 存在 `BTTTYName` 时，只有同时满足 `DeviceType = Serial`、`ClassOfDevice = 0` 和 `MaxACLPacketSize = 0`，才判定为内部伪串口并忽略。
2. 没有 `BTTTYName` 且存在数值型 `ConnectionHandle` 时，判定为活动连接。
3. 其他属性缺失、类型不符或部分匹配都判定为 unknown。

仅过滤 `ClassOfDevice = 0` 是不安全的，因为真实 BLE 设备也可能具有零class。只检查对象存在也不够，因为内部伪串口同样可能带合成 handle。

此外，以下情况也把整次查询标为 unknown：

- matching dictionary 或 iterator 无法取得；
- 返回对象不是 `IOService`；
- iterator 在遍历期间失效；
- 任一节点无法按上述规则确认。

在发出信号前会立即重新查询一次。查询结果与第二次查询之间仍存在无法完全消除的连接竞争窗口，但该窗口已缩短到单次查询后的极短时间；未知结果始终按“不可重启”处理。

## 5. 诊断与定位

Hook 状态使用已有的 `CodeSignHook`、`APFSHook` 属性，值为 2–7 时表示未启用及原因。

Watchdog 使用以下属性：

| 属性后缀 | 说明 |
| --- | --- |
| `WatchdogEnabled` | 符号、监听器和定时器均初始化成功时为 1 |
| `WatchdogState` | 0 禁用、1 等待进程、2 监控中、3 页脚首次/持续超阈值、4 有连接而阻止、5 未知状态而阻止、6 已请求重启、7 私符号或必要设施不受支持 |
| `WatchdogConnectionState` | 0 unknown、1 none、2 connected |
| `WatchdogActiveDevices` | 确认的活动节点数 |
| `WatchdogIgnoredDevices` | 按完整签名排除的内部伪串口数 |
| `WatchdogUnknownDevices` | 无法分类的节点数 |
| `WatchdogBluetoothDKB` | 最近一次可信的 physical footprint，单位 KiB |
| `WatchdogRestarts` | 已发出的 `SIGKILL` 请求数 |

`WatchdogState = 5` 不表示检测到了连接，而是表示任何阻止自动重启的不确定状态；应结合连接状态、设备计数和内核日志判断是 footprint 读取失败还是 IORegistry 模型不匹配。`WatchdogState = 7` 时自动重启完全禁用，APFS hook 不受影响。

## 6. 移植到新版 macOS 的检查表

1. **确认版本门禁。** 查阅对应 XNU 源码、KDK 或 Boot KC；不要先用`-apfsverifybeta` 在未验证版本上启用自动重启。
2. **核对符号与签名。** 检查 `_cs_validate_page`、`_apfs_vnop_verify`、`proc_task`、`get_task_phys_footprint`、`psignal` 的定义、声明、导出和调用约定。签名或语义改变时新增适配函数和类型，不强行复用旧指针。
3. **核对 Hook 入口。** 重新确认两个目标函数仍可分类为干净序言或可串联的 Lilu 路由；检查所有 APFS flags 路径。入口不匹配应继续拒绝挂接。
4. **核对 `apfs_vnop_verify` 布局。** 用实际 Boot KC 调用点和编译器布局验证字段偏移；布局改变时新增结构体和分派分支。
5. **核对 Boot KC 解析。** 用新的 fileset 验证边界、`__LINKEDIT`、section 符号和执行权限检查仍然成立。
6. **核对 IORegistry。** 在实际系统上分别观察无连接、A2DP/HFP、经典 HID、普通 BLE 外设和内部伪串口节点。把新事实加入主机测试和分类器；无法完整识别的新对象必须继续归为 unknown。
7. **先验证再允许信号。** 第一次在新系统测试时使用不会调用`psignal` 的测试构建，检查 `WatchdogBluetoothDKB`、`WatchdogConnectionState` 与各设备计数；确认后才启用实际信号。
8. **使用可恢复 EFI 验证。** 保存原 EFI 和启动项；确认 hook、watchdog的禁用状态不会影响原始文件系统路径。

增加新布局时，应同步更新：

- `APFSVerifyCompat.hpp` 的受支持主版本范围；
- `Sources/kern_start.cpp` 的 `ADDPR` 范围与 watchdog 初始化门禁；
- ABI、策略和元数据主机测试；
- README 与本兼容性文档中的验证状态。

## 7. 当前验证边界

- `APFSVerifyWatchdog.hpp` 的主机测试覆盖确认次数、连接/未知状态重置、伪串口过滤和每 generation 只发一次信号。
- 主机测试不执行 XNU 私有符号，也不模拟真实蓝牙连接。
- 私有进程函数签名已对照 Sonoma、Sequoia、Tahoe 的 XNU 源码；仍需在对应真机 Boot KC 上确认实际导出和调用。
- IORegistry 活动节点及内部伪串口形态目前只在 macOS 15.8.5 上直接观察；macOS 14 和 26 的 A2DP/HFP、经典 HID、BLE 连接组合尚未完成真机矩阵验证。
- 如果某个目标环境无法通过上述检查，当前实现的结果是禁用或阻止自动重启，而不是尝试未经验证的替代路径。
