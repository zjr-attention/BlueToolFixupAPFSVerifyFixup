# 更新日志

## [1.0.2] - 2026-12-31

### 更新内容

**kext 内 bluetoothd watchdog**

将 Watchdog 初始化从 Lilu 早期 `patcherLoaded` 回调移出。`IOBluetoothFamily` 加载回调解析所需私有符号（`proc_task`、`get_task_phys_footprint`、`psignal`），立即注册 `KAUTH_FILEOP_EXEC` 监听器，并启动低优先级周期 worker。没有启动宽限期：首个采样在回调之后异步执行，之后每 5 分钟采样，仍要求连续两次超过 32 MiB（`32768` KiB），并保留原有蓝牙连接 fail-closed 守卫。任何 Watchdog 专属初始化失败都只禁用 Watchdog，不影响 APFS Hook。

## [1.0.1] - 2026-12-28

### 更新内容

**bluetoothd 守护进程**

`Helper/watchdog-helper.m` 是一个 `KeepAlive` LaunchDaemon 二进制，监听 kext 加载时在 IORegistry 根发布的属性 `BlueToolFixupAPFSVerifyWatchdogEnabled`。每 30 秒用 `IORegistryEntryCreateCFProperty` 读一次该属性：属性为 `1` 时用 `footprint` 检查 `bluetoothd` 的物理页脚（RSS 会漏判，因为脏 `MALLOC_TINY` 页在 swap 中）。当页脚严格大于 50 MiB（`51200` KiB）、间隔 30 秒二次确认仍超过、且 `system_profiler SPBluetoothDataType` 的 `Connected:` 段无设备时，用 `killall` 重启 `bluetoothd`（launchd 3 秒内自动拉起）。属性消失（kext 卸载，如重启未加载）时递增 miss 计数，连续 3 次后用 `launchctl bootout` 自行卸载，驱动卸载后不残留守护进程。安装：`Scripts/install-bluetoothd-watchdog.sh install`（幂等，需 `sudo`）。

## [1.0.0]

- 初始发布。
