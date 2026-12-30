# Changelog

## [1.0.2] - 2026-12-30

### What's New

**In-kext bluetoothd watchdog**

Watchdog initialization has been removed from Lilu's early `patcherLoaded` callback. The `IOBluetoothFamily` kext-load callback resolves the required private symbols and allocates only one low-priority delayed bootstrap call; after a 120-second grace period, that worker registers KAUTH and allocates the recurring watchdog worker. These activation operations no longer run on the APFS hook setup path. After a 120-second startup grace period, the low-priority worker uses `proc_iterate` once to discover a `bluetoothd` that was already running before KAUTH registration; the initial token is installed only if no newer EXEC event has won the race. Subsequent footprint samples run every 5 minutes, with two consecutive samples still required above 50 MiB and the existing fail-closed Bluetooth connection guard unchanged. Any watchdog-specific initialization failure disables only the watchdog; APFS hooks are not gated by it.

## [1.0.1] - 2026-12-28

### What's New

**bluetoothd watchdog**

`Helper/watchdog-helper.m` is a single `KeepAlive` LaunchDaemon binary that watches the IORegistry root property `BlueToolFixupAPFSVerifyWatchdogEnabled`, published by the kext while it is loaded. Every 30 seconds it reads that property with `IORegistryEntryCreateCFProperty`; while it is `1` it checks `bluetoothd`'s physical footprint via `footprint` (RSS understates the leak, since dirty `MALLOC_TINY` pages sit in swap). When the footprint is strictly greater than 50 MiB (`51200` KiB), confirmed twice 30 seconds apart, and `system_profiler SPBluetoothDataType` shows no device in the `Connected:` section, it restarts `bluetoothd` with `killall` (launchd restarts it within 3 seconds). When the property is absent (kext unloaded, e.g. reboot without it) a miss counter is incremented, and after 3 consecutive misses the daemon boots itself out with `launchctl bootout`, so no watchdog survives the driver. Install with `Scripts/install-bluetoothd-watchdog.sh install` (idempotent, `sudo`).

## [1.0.0]

- Initial release.
