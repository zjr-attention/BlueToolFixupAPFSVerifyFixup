# Changelog

## [1.0.3] - 2026-12-30

### Fixes

**Fix the 1.0.2 boot-progress hang**

After the 1.0.2 `KAUTH_FILEOP_EXEC` callback matched `bluetoothd`, it immediately acquired process/task references and scheduled diagnostics from the exec context. That left `bluetoothd` stuck before reaching its main program while the login progress remained at `loginwindow Boot`. Version 1.0.3 reduces the exec callback to comparing the path already resolved by XNU and atomically recording a PID/generation token with a lock-free CAS. Process lookup, task references, footprint reads, IORegistry queries, and signalling now all run on the 30-second watchdog thread. The watchdog remains enabled rather than being removed.

## [1.0.2] - 2026-12-30

### What's New

**In-kext bluetoothd watchdog**

Removed `Helper/`, `LaunchDaemons/`, and the installation script; no root userland daemon registration is required. The kext now tracks `bluetoothd` through a `KAUTH_FILEOP_EXEC` listener and retains process/task references, reads its physical footprint every 30 seconds through dynamically resolved private XNU symbols, and sends `SIGKILL` after two consecutive samples above 50 MiB while IORegistry contains no active `IOBluetoothDevice`. launchd restarts the job through its existing `KeepAlive` policy. The internal incoming-serial pseudo-device is filtered only on its complete known signature. Missing or invalid symbols, abnormal footprint values, unfamiliar property shapes, and incomplete IORegistry walks fail closed without signalling. Added watchdog state, connection, device, footprint, and restart diagnostics plus host policy tests; the compatibility and porting process for unstable interfaces is documented in `docs/UNSTABLE_ABI_COMPATIBILITY.md`.

## [1.0.1] - 2026-12-28

### What's New

**bluetoothd watchdog**

`Helper/watchdog-helper.m` is a single `KeepAlive` LaunchDaemon binary that watches the IORegistry root property `BlueToolFixupAPFSVerifyWatchdogEnabled`, published by the kext while it is loaded. Every 30 seconds it reads that property with `IORegistryEntryCreateCFProperty`; while it is `1` it checks `bluetoothd`'s physical footprint via `footprint` (RSS understates the leak, since dirty `MALLOC_TINY` pages sit in swap). When the footprint is strictly greater than 50 MiB (`51200` KiB), confirmed twice 30 seconds apart, and `system_profiler SPBluetoothDataType` shows no device in the `Connected:` section, it restarts `bluetoothd` with `killall` (launchd restarts it within 3 seconds). When the property is absent (kext unloaded, e.g. reboot without it) a miss counter is incremented, and after 3 consecutive misses the daemon boots itself out with `launchctl bootout`, so no watchdog survives the driver. Install with `Scripts/install-bluetoothd-watchdog.sh install` (idempotent, `sudo`).

## [1.0.0]

- Initial release.
