# BlueToolFixupAPFSVerifyFixup

[English](README.md) | **简体中文**

一个独立的 `Lilu` 内核扩展原型，用于绕过 `BlueToolFixup` 在内存中修改
`/usr/sbin/bluetoothd` 与 `/usr/sbin/BlueTool` 代码页后引发的代码签名和 APFS
完整性校验失败。

本项目不替代 `BlueToolFixup`，也不包含 `Intel HCI`、`BLE 广播` 或 USB 传输代码。
它不会伪造代码签名结果 或 `APFS 哈希`；目标是让原始校验器看到 `BlueToolFixup`
修改内存代码页之前的原始字节。

## 项目概览

| 项目 | 值 |
| --- | --- |
| 支持系统 | macOS 14 Sonoma → macOS 26 Tahoe（Darwin 23–25），仅 x86_64 |
| 页大小 | 4 KiB |
| 二进制验证样本 | Sonoma 14.6.1（23G93）、Sequoia 15.8.3（24H241）、Tahoe 26.6.2（25G83） |
| 必需运行环境 | `Lilu 1.7.3` |
| 配合使用的插件 | `BlueToolFixup 2.7.2` |
| Bundle Identifier | `com.github.zjr-attention.BlueToolFixupAPFSVerifyFixup` |
| 加载顺序 | `Lilu` → `BlueToolFixup` → `BlueToolFixupAPFSVerifyFixup` |

## 测试机信息

**其他系统版本需要自行测试兼容性。**

| 项目 | 值 |
| --- | --- |
| macOS | 15.8.3（Sequoia，构建 24H241） |
| Darwin 内核 | 24.6.0（xnu-11417.140.69.713.47~2/RELEASE_X86_64），x86_64 |
| 蓝牙控制器 | Broadcom BCM20702A0，固件v16654 c8192 |
| Lilu | 1.7.3 |
| BlueToolFixup | 2.7.2 |
| BlueToolFixupAPFSVerifyFixup | 1.0.2 |

## 工作原理

### 代码签名校验

1. 通过 `Lilu` `routeMultipleLong()` 挂接 XNU 的 `_cs_validate_page`。
2. 只跟踪 `/usr/sbin/bluetoothd` 和 `/usr/sbin/BlueTool`，以
   `(vnode_t address, vnode_vid)` 作为不透明的文件标识，不解引用已保存的
   vnode 令牌，也不长期持有 vnode 指针。
3. 记录被修改页的原始内容和补丁后内容，每个目标最多 32 页。重新进行代码签名
   校验时，仅当页面仍与记录的补丁后字节一致，才临时恢复原始页面。
4. 在持有共享状态锁期间完整执行下游 `_cs_validate_page` 调用链，再记录调用链
   结束后的最终页面。按要求的加载顺序，该快照会包含 `BlueToolFixup` 的修改。
5. 如果页面既不匹配原始内容，也不匹配记录的补丁内容，则丢弃旧记录，绝不会把
   未知内容提升为新的“原始”快照。

### APFS 校验

1. 在 `Lilu` 早期 patcher 回调阶段从 Boot Kernel Collection 解析
   `_apfs_vnop_verify` 地址，避免 Boot KC 符号表随后被释放。APFS 加载后，还会
   确认该提前解析的地址位于当前 APFS 映像范围内。
2. 校验时检查缓冲区是否与已记录的补丁页重叠。恢复必须整体成功：所有相关重叠页
   都必须仍与记录的补丁后字节一致，否则不修改任何页面。
3. 分配一份验证缓冲区的私有副本，只在副本中恢复原始字节，然后用复制的参数调用
   原始 APFS 校验器。活动内存页和原始验证缓冲区不会被修改。
4. 如果标识检查失败、内存分配失败、验证范围超过 1 MiB， 或 flags 不受支持，则
   把未修改的参数直接交给原始校验器。这是为了保证系统稳定性的 fail-open 策略，
   原始哈希不匹配仍可能出现。

### 诊断信息

hook 状态和计数器通过线程调用发布到 IORegistry 根节点，而不是直接从校验 hook
中访问 IORegistry。详见 [IORegistry 诊断](#ioregistry-诊断)。

## 版本兼容性

- **声明范围：** `ADDPR(config)` 将 `KernelVersion::Sonoma` 声明为最小版本、
  `KernelVersion::Tahoe` 声明为最大版本。其他内核主版本会由 `Lilu` 以
  `Error::IncompatibleOS` 拒绝。
- **主版本支持：** APFS hook 接受 Darwin 主版本 23、24、25，不要求逐构建登记，
  也不维护逐构建 prologue 白名单。
- **ABI 分发：** Sonoma 与 Sequoia 使用 72 字节的 `VerifyArgsBase` 布局；Tahoe
  使用 80 字节的 `VerifyArgsTahoe` 布局，`verifyKind` 位于 offset `0x48`。
  活动 hook 会在运行期选择匹配的 ABI 与 wrapper。
- **入口安全：** 干净入口必须以标准 x86_64 帧指针序列 `55 48 89 E5`
  （`push rbp; mov rbp, rsp`）开头；其后的压栈和栈帧指令允许随构建变化。
  已有 `Lilu` 中/长跳转 `FF 25` 可以继续链接，`E9` 短跳转和未知入口一律拒绝挂接。
  `Lilu` 会在生成 trampoline 时反汇编并搬运完整指令，解析失败则安全放弃挂接。
- **校验 flags：** 只对文件数据缓冲区处理 flags `0`、`WITH_CONTEXT`（`2`）以及
  Sonoma–Tahoe mapped-data 路径的 `WITH_CONTEXT | CONTEXT_FREE`（`6`）。
  Tahoe 的 `PRECOMPUTED` 路径（`8`  或 `10`）保存的是预计算校验数据而非文件数据，
  因此与其他未知组合一样原样透传。

## 构建与测试

需要 macOS、Xcode 命令行工具、`git`，以及用于元数据检查的 Python 3。

```sh
./Scripts/prepare-deps.sh
./Tests/run-host-tests.sh
./Scripts/build.sh
```

`Scripts/prepare-deps.sh` 会拉取固定提交的 `Lilu` 1.7.3 和 `MacKernelSDK`。
`Scripts/build.sh` 也会调用该脚本，然后运行带 sanitizer 的主机测试，再同时
编译 Release 与 Debug 两套 x86_64 kext（Debug 配置定义 `DEBUG=1` 并嵌入
`dwarf` 符号），并对每个产物执行 ad-hoc 签名和校验。

- 构建日志：`~/Desktop/BlueToolFixupAPFSVerifyFixup-build.log`
- 构建产物：`Build/Products/Release/BlueToolFixupAPFSVerifyFixup.kext` 和
  `Build/Products/Debug/BlueToolFixupAPFSVerifyFixup.kext`

可通过 `BUILD_LOG`、`BUILD_PRODUCTS` 覆盖上述路径，通过 `CONFIGURATIONS`
选择部分配置（例如 `CONFIGURATIONS=Release`），或通过旧的 `CONFIGURATION`
只构建单一配置。

### 发布流水线

合并发布 PR 前，需要将
`BlueToolFixupAPFSVerifyFixup.xcodeproj/project.pbxproj` 中的
`MARKETING_VERSION` 设置为待发布版本，并在 `CHANGELOG.md`、
`CHANGELOG.zh-CN.md` 中同时新增匹配的 `## [X.Y.Z]` 章节。版本不得低于
最新 GitHub Release；版本相等时会按同版本重建并替换现有 Release 资产。
PR 合并后，GitHub Actions 流水线会校验版本和变更日志，
运行测试，构建 Release 与 Debug 两套 x86_64 kext，将两个 ZIP 上传为
workflow artifact，并发布对应的 GitHub Release。流水线不会创建或批准
PR，也不会自行修改版本号。

## OpenCore 安装

将构建出的 `BlueToolFixupAPFSVerifyFixup.kext` 放入 `EFI/OC/Kexts`，并在
`Kernel -> Add` 中添加。

加载顺序必须保持为
**`Lilu` → `BlueToolFixup` → `BlueToolFixupAPFSVerifyFixup`**。本插件必须在
`BlueToolFixup` 之后加载，才能观察到其修改后的页面。除非另有 Intel 平台功能需求，
否则不要添加 `BTLEAdvFixup`。

### 启动参数

- `-apfsverifyoff`：通过 `Lilu` 的正常机制禁用本插件。
- `-apfsverifybeta`：测试时越过 `Lilu` 的版本范围检查。
  该参数不会绕过 APFS hook 的 Darwin 23–25 要求。

正常使用时不需要添加任何启动参数。

## 启动后检查

首先检查 hook 状态：

```sh
ioreg -l -w0 | grep -E '"BlueToolFixupAPFSVerify(APFSHook|CodeSignHook)"'
```

只有 `BlueToolFixupAPFSVerifyCodeSignHook` 和
`BlueToolFixupAPFSVerifyAPFSHook` 都为 `1`，完整规避路径才处于启用状态。
仅看到 kext 出现在 `kmutil showloaded` 中并不代表 hook 已安装。

### Hook 状态值

| 值 | 含义 |
| --- | --- |
| 0 | 尚未尝试 |
| 1 | 已安装 |
| 2 | 已被启动参数禁用 |
| 3 | 未找到符号 |
| 4 | 已有 hook  或入口不安全 |
| 5 | 不支持短跳转路径 |
| 6 | hook 安装失败 |
| 7 | 内核不受支持（不在 Sonoma–Tahoe 范围内） |

### IORegistry 诊断

所有计数器都使用 `BlueToolFixupAPFSVerify` 前缀：

| 属性后缀 | 含义 |
| --- | --- |
| `CodeSignHook`、`APFSHook` | hook 状态值 |
| `BluetoothDPages`、`BlueToolPages` | 当前已跟踪的补丁页数量 |
| `PageOverflows` | 两个目标当前无法记录的补丁页数量（实时值） |
| `PageRecordUnrecorded` | 无法记录的独立补丁页累计数量 |
| `Calls` | 所有 APFS 校验调用，包括透传调用 |
| `CopyPreparations` | 成功准备好的私有验证副本数量 |
| `RestoredOverlaps` | 私有副本中累计恢复的页面重叠数量 |
| `CopySuccesses`、`CopyFailures` | 使用私有缓冲区调用原始校验器的成功/失败次数 |
| `BluetoothDOverlaps`、`BlueToolOverlaps` | 各目标恢复的页面重叠数量 |
| `BluetoothDCopySuccesses`、`BlueToolCopySuccesses` | 各目标通过 APFS 校验的次数 |
| `OriginalFallbacks` | 未创建私有副本、直接透传的调用次数 |
| `AllocationFailures` | 私有缓冲区分配失败次数 |
| `IdentityMismatches` | 检测到的 vnode generation  或文件标识竞争次数 |
| `CodeSignRevalidations` | 为重新校验恢复页面的次数 |
| `CodeSignRestorations`、`CodeSignRestoreFailures` | 成功恢复与页面内容异常次数 |
| `WatchdogEnabled` | kext 内 watchdog 成功初始化时为 `1` |
| `WatchdogState` | 运行状态：0 禁用、1 等待 `bluetoothd`、2 监控中、3 页脚过高、4 因已连接设备阻塞、5 因未知状态阻塞、6 已请求重启、7 不受支持 |
| `WatchdogConnectionState` | 活动设备查询结果：0 未知、1 无连接、2 有连接 |
| `WatchdogActiveDevices`、`WatchdogIgnoredDevices`、`WatchdogUnknownDevices` | 识别到的活动 `IOBluetoothDevice` 节点数、过滤的内部伪串口节点数、无法识别的节点数 |
| `WatchdogBluetoothDKB` | 最近一次读取的 `bluetoothd` 物理页脚，单位 KiB |
| `WatchdogRestarts` | 对超过阈值且处于空闲状态的进程发出的 `SIGKILL` 次数 |

查看全部属性：

```sh
ioreg -l -w0 | grep '"BlueToolFixupAPFSVerify'
```

`PageOverflows` 是实时值，在文件标识重新绑定、清空记录时会归零。
`PageRecordUnrecorded` 会在两次文件标识重绑之间按增量累计该 gauge，重绑后跟随
归零后的新值。当前值非零，说明当前文件标识至少有一个补丁页未能纳入保护范围。

## 运行时与 APFS 验证

通过可恢复的 OpenCore EFI 启动 macOS 14.x、15.x  或 26.x 后，运行：

```sh
./Scripts/validate-macos-runtime.sh --stress-warn
```

脚本会检查 x86_64 与 macOS 14/15/26，要求两个 hook 状态均为 `1`，检查
`bluetoothd` 与 `BlueTool` 的签名，在受控 WARN 级内存压力下重新读取两个目标，
并把前后 IORegistry 计数器和相关日志保存到桌面。

`BlueToolFixup` 会直接修改 vnode 页缓存中的 `bluetoothd` 页面，因此即使已封印的
只读系统卷仍然完整，`codesign --verify /usr/sbin/bluetoothd` 也可能报告字节被
修改。脚本只有在同时满足以下条件时才接受该状态：Authenticated Root 已启用、
`/` 为 APFS sealed read-only 挂载、`BlueToolFixup` 已加载、目标位于该根卷，并且
签名元数据仍可读取。其他任何验签失败仍会中止测试。

运行前请先保存工作；压力阶段可能暂时拖慢系统。脚本不会触发 CRITICAL 级内存压力。

一次确定的 APFS 路径通过必须同时满足：

- `CopyPreparations`、`RestoredOverlaps`、`BluetoothDCopySuccesses` 与
  `BlueToolCopySuccesses` 均增加；
- `CopyFailures` 没有增加；
- 两个 hook 状态保持为 `1`；
- 两个目标可执行文件的签名检查均通过， 或属于上述已确认的封印根卷 /
  `BlueToolFixup` 内存修改情形。

如果上述计数器没有增加，结果应判定为**无结论**，不能算通过：该轮测试没有证明
某个跨补丁页的压缩校验块确实经过了修复后的重新校验。

## bluetoothd 内存泄漏与守护进程

### 问题原因

在参考机（macOS 15.8.5、x86_64、Broadcom BCM20702A0 USB 蓝牙、固件
v16654 c8192、`BlueToolFixup 2.7.2`）上，`bluetoothd` 运行 6 天后
**Physical Footprint 达 945 MB**。`footprint -pid` 显示其中 941 MB 为
950 个区的 Dirty `MALLOC_TINY` 脏页，而 RSS 仅 24.9 MiB（脏页在 swap
中）；活动监视器显示端口数 207,373。该泄漏与 `BlueToolFixup` +
`BrcmPatchRAM` 栈的同类报告一致：`bluetoothd` 轮询不存在的 Wi-Fi
接口做 coex 协调，每天泄漏约 300 MB、端口数涨到十万量级。本插件只
跟踪 4 个补丁页、不在 `bluetoothd` 中分配用户内存，泄漏在
`BlueToolFixup` / `bluetoothd` 本身，不在本插件的 APFS 校验路径。

coex 轮询是根据同类报告提出的推测；已测得的事实是页脚大小、
`MALLOC_TINY` 脏页分布、RSS 很低和端口数。用 `killall bluetoothd`
重启后页脚降至约 5 MB，但会断开所有已配对设备，因此手动重启只适合
蓝牙空闲时。

### 修复：kext 内 watchdog

不再需要 LaunchDaemon 或安装步骤。kext 通过 `KAUTH_FILEOP_EXEC`
监听器定位 `bluetoothd`。Watchdog 不在 Lilu 的早期 `patcherLoaded`
回调中初始化，而是在 `IOBluetoothFamily` 加载回调中解析私有符号并立即注册
exec 监听器：该回调发生在 `launchd` 启动 `bluetoothd` 之前（2026-12-30 24.6.0
开机日志中 `IOBluetoothFamily` start 17:59:11.562，`bluetoothd` 17:59:13.35），
所以开机时第一次 exec 就能被观察到，不再需要枚举进程列表。之后只分配一个
低优先级周期 worker 并异步执行首次采样，没有启动宽限期：首个采样时 token 可能
还是空的（`bluetoothd` 尚未 exec），随后每 5 分钟一轮的窗口自然会覆盖启动阶段；
确认本身又要求连续两次超阈值，所以宽限期是多余的。exec 上下文回调只使用 XNU
已提供的路径，不分配内存、不做 I/O，只原子记录 PID/generation token；进程查找
和 task 引用都在 watchdog 线程中完成，绝不在 `exec` 内执行。之后每 5 分钟通过
动态解析的 XNU 符号读取 task 物理页脚。以下条件全部成立时，kext 只向已跟踪进程发送
`SIGKILL`，由现有 `com.apple.bluetoothd` `KeepAlive` 任务交给 launchd
拉起：

- 物理页脚（非 RSS）严格大于 50 MiB（`51200` KiB），且连续两次样本
  均超过阈值，采样间隔 5 分钟；
- IORegistry 枚举完整，并且没有活动的 `IOBluetoothDevice` 节点；
- 唯一允许忽略的节点必须完全匹配内部 incoming-serial 伪设备特征
  （同时具有 `BTTTYName`、`DeviceType = Serial`、`ClassOfDevice = 0`、
  `MaxACLPacketSize = 0`）。只匹配到部分特征或不认识的结构一律视为
  未知，不当作空闲。

真正发信号前会立即再次查询连接状态。迭代器失效、属性缺失、节点结构
无法识别或页脚读取失败都属于 `Unknown`；任何未知状态都会阻止重启，
并清除“页脚连续超阈值”的确认进度。

### 私有 ABI 兜底

所有不稳定接口的清单、失败矩阵、诊断方式和新版 macOS 移植检查表见
[《不稳定 ABI 兼容性说明》](docs/UNSTABLE_ABI_COMPATIBILITY.md)。

`proc_task`、`get_task_phys_footprint` 和 `psignal` 是 XNU 私有符号，因此
kext 在 Bluetooth kext 加载回调中运行期解析，而不是链接时形成静态依赖。
watchdog 只在声明的 Darwin 23–25 范围内启用，并且只有这三个地址都解析为可信
内核地址时才启动。插件不依赖静态函数 `proc_iterate`：它不在内核符号表里，
以前只能靠 `_shutdown_sockets_on_interface` 的尾调用字节模式反推地址，内核
编译一变就可能失效，因此这条初始扫描已整体移除。若 Bluetooth kext 回调
一直没有到达，Watchdog 保持延迟状态；监听器注册失败、worker 分配
失败、符号缺失、符号地址异常、页脚值超出合理范围、取得 task 引用失败或
IORegistry 遍历不完整时，只会禁用或阻塞 watchdog；APFS 页面规避继续正常工作，
不会退回到可能误杀进程的弱信号路径。如果 kext 是在 `bluetoothd` 已经运行之后
才热加载的，watchdog 要等下一次 `bluetoothd` exec 事件才开始跟踪，期间
`WatchdogState = 1`。

无需查看内核日志即可检查 watchdog：

```sh
ioreg -l -w0 | grep -E 'BlueToolFixupAPFSVerifyWatchdog|BlueToolFixupAPFSVerifyWatchdogBluetoothDKB'
```

`WatchdogEnabled = 1` 且 `WatchdogState = 2` 表示 kext 正在正常监控；
当前连接守卫结果另见 `WatchdogConnectionState`。`WatchdogState = 7`
表示私有符号或其他必要设施不可用，watchdog 已安全禁用；`8` 表示 Watchdog
仍处于延迟激活阶段（等待 `IOBluetoothFamily` 加载回调）。

### 验证

```sh
./Tests/run-host-tests.sh
```

主机测试覆盖连续确认策略、伪串口过滤、未知状态 fail-closed 行为、5 分钟采样
间隔，以及进程 generation/token 初始化。主机测试不会执行 XNU 私有符号，也不会
建立真实蓝牙连接。在依赖全版本自动重启前，应在 macOS 14、15、26 上分别
实测 A2DP/HFP、经典 HID 与 BLE 连接，确认各状态下
`WatchdogActiveDevices` 非零。

## 限制与安全说明

- 主机测试只验证可移植逻辑，不会模拟 XNU、APFS、`Lilu` 的实时 trampoline 生成、
  VM 页面换入 或真实代码签名校验。
- 72 字节 Sonoma/Sequoia ABI 与 80 字节 Tahoe ABI 已对照 Sonoma 14.6.1
  （23G93）、Sequoia 15.8.3（24H241）和 Tahoe 26.6.2（25G83）Boot KC 验证。
- 如果受支持构建的目标函数不再使用期望的帧指针 prologue，插件会安全地
  拒绝挂接。若外部补丁同样以该 prologue 开头， 或同样使用 `Lilu` 的 `FF 25`
  编码，仅凭字节无法区分；不要将本插件与针对相同函数的其他非 `Lilu` patcher
  混用。
- 每个目标最多记录 32 页。溢出会被计数，且不会覆盖已有记录；无法记录的页面不在
  本规避方案的覆盖范围内。
- 验证缓冲区超过 1 MiB 时原样透传。该上限是保守的资源限制，不代表 APFS 的实际
  最大验证块大小。
- 页面表、私有缓冲区路径和 hook 生命周期仅支持 x86_64 与 4 KiB 页。
- watchdog 依赖未公开的 XNU 进程符号以及 `IOBluetoothFamily` 的
  IORegistry 结构。每个受支持 macOS 主版本都必须重新验证；数据缺失或
  结构变化时只会禁用自动重启，不会猜测处理。

## 项目结构

| 路径 | 作用 |
| --- | --- |
| `Sources/kern_start.cpp` | XNU/Lilu 适配、hook 安装、IORegistry 诊断及 kext 内 watchdog |
| `Sources/kmod_info.cpp` | 显式 kext 入口接线和 kmod_info 元数据 |
| `APFSVerifyPages.hpp` | 页面快照、文件标识、重叠恢复 |
| `APFSVerifyPageCapture.hpp` | `_cs_validate_page` 状态转换 |
| `APFSVerifyBuffer.hpp` | 私有验证缓冲区准备 |
| `APFSVerifyRuntime.hpp` | 共享编排与回退策略 |
| `APFSVerifyKCSymbol.hpp` | 带边界检查的 Boot KC Mach-O fileset 符号查找 |
| `APFSVerifyArgs.hpp` | Sonoma/Sequoia/Tahoe vnop_verify 统一布局与运行期 ABI 选择 |
| `APFSVerifyCompat.hpp`、`APFSVerifyHookPolicy.hpp` | 版本范围与入口路由策略 |
| `APFSVerifyDiagnostics.hpp` | hook 状态与原子计数器 |
| `APFSVerifyWatchdog.hpp` | 可在主机测试的 watchdog 连续确认策略与保守的 `IOBluetoothDevice` 分类器 |
| `docs/UNSTABLE_ABI_COMPATIBILITY.md` | 所有不稳定接口的兼容规则、fail-closed 行为、诊断与移植检查表 |
| `Scripts/` | 依赖准备、构建和运行时验证 |
| `Tests/` | 主机测试、plist 元数据检查和守护进程测试 |

## 参考资料

- [Lilu kernel patcher（固定提交）](https://github.com/acidanthera/Lilu/blob/05001c3997eb2d7f342ebf006068702732710e37/Lilu/Sources/kern_patcher.cpp)
- [BlueToolFixup 2.7.2](https://github.com/acidanthera/BrcmPatchRAM/blob/2.7.2/BrcmPatchRAM/BlueToolFixup.cpp)
- [BTLEAdvFixup 参考实现](https://github.com/retropineaple/ForbiddenItlwm/blob/main/BTLEAdvFixup/kern_start.cpp)
- [XNU 11417.140.69 vnode_if.h](https://github.com/apple-oss-distributions/xnu/blob/xnu-11417.140.69/bsd/sys/vnode_if.h)
- [XNU 11417.140.69 vfs_cluster.c](https://github.com/apple-oss-distributions/xnu/blob/xnu-11417.140.69/bsd/vfs/vfs_cluster.c)
- [XNU 11417.140.69 decmpfs.c](https://github.com/apple-oss-distributions/xnu/blob/xnu-11417.140.69/bsd/kern/decmpfs.c)
- [XNU 12377.121.6 vnode_if.h](https://github.com/apple-oss-distributions/xnu/blob/xnu-12377.121.6/bsd/sys/vnode_if.h)
- [XNU 12377.121.6 vfs_cluster.c](https://github.com/apple-oss-distributions/xnu/blob/xnu-12377.121.6/bsd/vfs/vfs_cluster.c)
