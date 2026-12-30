# 更新日志

## [1.0.2] - 2026-12-30

### 更新内容

**kext 内 bluetoothd watchdog**

移除 `Helper/`、`LaunchDaemons/` 和安装脚本，不再要求用户注册 root 守护进程。kext 通过 `KAUTH_FILEOP_EXEC` 跟踪 `bluetoothd`；exec 回调只比较 XNU 已解析的路径并通过无锁 CAS 记录 PID/generation。进程查找、task 引用、页脚读取、IORegistry 查询和信号全部在每 30 分钟运行的 watchdog 线程执行。连续两次、间隔 30 分钟超过 50 MiB 且 IORegistry 中没有活动 `IOBluetoothDevice` 时，向已跟踪进程发送 `SIGKILL`，由 launchd 现有 `KeepAlive` 机制重新拉起。内部 incoming-serial 伪设备按完整特征过滤；符号缺失、符号地址异常、页脚异常、属性形态变化或 IORegistry 遍历不完整都会 fail-closed，不发送信号。新增 `WatchdogState`、连接状态、设备计数、页脚和重启次数诊断及主机策略测试；不稳定接口的兼容与移植流程记录在 `docs/UNSTABLE_ABI_COMPATIBILITY.md`。

**修复初版 1.0.2 的启动卡进度条**

初版 1.0.2 在 `KAUTH_FILEOP_EXEC` 命中 `bluetoothd` 后，立即在 exec 上下文取得 process/task 引用并调度发布线程，导致 `bluetoothd` 卡在进入主程序之前，系统登录进度停在 `loginwindow Boot`。修正后的 1.0.2 将上述操作全部移到 watchdog 线程，watchdog 保持启用。

## [1.0.1] - 2026-12-28

### 更新内容

**bluetoothd 守护进程**

`Helper/watchdog-helper.m` 是一个 `KeepAlive` LaunchDaemon 二进制，监听 kext 加载时在 IORegistry 根发布的属性 `BlueToolFixupAPFSVerifyWatchdogEnabled`。每 30 秒用 `IORegistryEntryCreateCFProperty` 读一次该属性：属性为 `1` 时用 `footprint` 检查 `bluetoothd` 的物理页脚（RSS 会漏判，因为脏 `MALLOC_TINY` 页在 swap 中）。当页脚严格大于 50 MiB（`51200` KiB）、间隔 30 秒二次确认仍超过、且 `system_profiler SPBluetoothDataType` 的 `Connected:` 段无设备时，用 `killall` 重启 `bluetoothd`（launchd 3 秒内自动拉起）。属性消失（kext 卸载，如重启未加载）时递增 miss 计数，连续 3 次后用 `launchctl bootout` 自行卸载，驱动卸载后不残留守护进程。安装：`Scripts/install-bluetoothd-watchdog.sh install`（幂等，需 `sudo`）。

## [1.0.0]

- 初始发布。
