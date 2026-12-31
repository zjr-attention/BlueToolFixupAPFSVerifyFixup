# BlueToolFixupAPFSVerifyFixup

**English** | [简体中文](README.zh-CN.md)

An independent `Lilu` kernel-extension prototype that works around code-signature
and APFS verification failures caused by `BlueToolFixup`'s in-memory page patches
to `/usr/sbin/bluetoothd` and `/usr/sbin/BlueTool`.

**This project does not replace `BlueToolFixup` and does not contain `Intel HCI`, `BLE`
advertising, or USB transport code. It does not fake a code-signature result or
`APFS hash`; its goal is to give the unmodified verifiers the original bytes they
would have checked before `BlueToolFixup` patched them in memory.**

## At a Glance

| Item | Value |
| --- | --- |
| Supported system | macOS 14 Sonoma → macOS 26 Tahoe (Darwin 23–25), x86_64 only |
| Page size | 4 KiB |
| Binary-validation samples | Sonoma 14.6.1 (23G93), Sequoia 15.8.3 (24H241), Tahoe 26.6.2 (25G83) |
| Required runtime | `Lilu 1.7.3` |
| Intended companion | `BlueToolFixup 2.7.2` |
| Bundle identifier | `com.github.zjr-attention.BlueToolFixupAPFSVerifyFixup` |
| Load order | `Lilu` → `BlueToolFixup` → `BlueToolFixupAPFSVerifyFixup` |

## Test Machine Information

**Other system versions need to be tested for compatibility yourself.**

| Item | Value |
| --- | --- |
| macOS | 15.8.3 (Sequoia, build 24H241) |
| Darwin kernel | 24.6.0 (xnu-11417.140.69.713.47~2/RELEASE_X86_64), x86_64 |
| Bluetooth controller | Broadcom BCM20702A0, firmware v16654 c8192 |
| Lilu | 1.7.3 |
| BlueToolFixup | 2.7.2 |
| BlueToolFixupAPFSVerifyFixup | 1.0.2 |

## How It Works

### Code-signature validation

1. Hooks XNU `_cs_validate_page` through `Lilu` `routeMultipleLong()`.
2. Tracks only `/usr/sbin/bluetoothd` and `/usr/sbin/BlueTool`, using
   `(vnode_t address, vnode_vid)` as an opaque file identity. It never
   dereferences a stored vnode token or retains a vnode pointer.
3. Records the original and patched contents of changed pages, up to 32 pages per
   target. When a page still contains the recorded patched bytes, the wrapper
   temporarily restores the original page for signature validation.
4. Runs the complete downstream `_cs_validate_page` chain while holding the
   shared state lock, then records the final post-chain bytes. With the required
   load order, this snapshot includes `BlueToolFixup`'s patches.
5. If a page matches neither the original nor the recorded patched image, the
   stale record is discarded and the unknown bytes are never promoted to a new
   "original" snapshot.

### APFS verification

1. Resolves the APFS `_apfs_vnop_verify` address from the Boot Kernel Collection
   during `Lilu`'s early patcher callback, before the Boot KC symbol table may be
   released. When APFS loads, the address must fall inside the loaded APFS image.
2. On verification, checks whether the buffer intersects tracked patched pages.
   Restoration is all-or-nothing: every overlapping patched page must still
   contain its recorded patched bytes.
3. Allocates a private copy of the verification buffer, restores original bytes
   only in that copy, and calls the original APFS verifier with copied arguments.
   The live buffer and executable pages are not modified by this path.
4. If identity checks fail, allocation fails, the request exceeds 1 MiB, or the
   verification flags are unsupported, the untouched arguments go to the
   original verifier. This is fail-open for system stability; the original hash
   mismatch may still occur.

### Diagnostics

Hook status and counters are published on the IORegistry root from a thread call,
not from the verification hooks themselves. See [IORegistry Diagnostics](#ioregistry-diagnostics).

## Compatibility

- **Declared range:** `ADDPR(config)` declares `KernelVersion::Sonoma` as the
  minimum and `KernelVersion::Tahoe` as the maximum. `Lilu` rejects other kernel
  major versions with `Error::IncompatibleOS`.
- **Major-version support:** the APFS hook accepts Darwin majors 23, 24, and 25.
  There is no per-build allow-list or per-build prologue registration table.
- **ABI dispatch:** Sonoma and Sequoia use the 72-byte `VerifyArgsBase` layout.
  Tahoe uses the 80-byte `VerifyArgsTahoe` layout with `verifyKind` at offset
  `0x48`. The active hook selects the matching ABI and wrapper at runtime.
- **Entry safety:** a clean entry must start with the standard x86_64
  frame-pointer sequence `55 48 89 E5` (`push rbp; mov rbp, rsp`). The following
  stack-frame instructions may vary across builds. Existing `Lilu` medium and long
  `FF 25` routes are chainable; `E9` short routes and unknown entries are refused.
  `Lilu` still disassembles and relocates complete instructions when building the
  trampoline and fails the route safely if decoding fails.
- **Verification flags:** file-data buffers are rewritten only for flags `0`,
  `WITH_CONTEXT` (`2`), and the Sonoma–Tahoe mapped-data
  `WITH_CONTEXT | CONTEXT_FREE` (`6`). Tahoe's `PRECOMPUTED` path (`8` or `10`)
  contains precomputed verification data rather than file data and passes through
  unchanged, as do context-allocation and unknown combinations.

## Build And Test

Requirements: macOS with Xcode command-line tools, `git`, and Python 3 for the
metadata test.

```sh
./Scripts/prepare-deps.sh
./Tests/run-host-tests.sh
./Scripts/build.sh
```

`Scripts/prepare-deps.sh` fetches pinned commits of `Lilu` 1.7.3 and `MacKernelSDK`.
`Scripts/build.sh` also invokes it, runs the sanitizer-backed host tests, then
builds both the Release and Debug x86_64 kexts (the Debug configuration defines
`DEBUG=1` and embeds `dwarf` symbols), ad-hoc signing and verifying each one.

- Build log: `~/Desktop/BlueToolFixupAPFSVerifyFixup-build.log`
- Products: `Build/Products/Release/BlueToolFixupAPFSVerifyFixup.kext` and
  `Build/Products/Debug/BlueToolFixupAPFSVerifyFixup.kext`

Set `BUILD_LOG` or `BUILD_PRODUCTS` to override those paths, `CONFIGURATIONS`
to select a subset (for example `CONFIGURATIONS=Release`), or the legacy
`CONFIGURATION` to build exactly one configuration.

### Release Workflow

Before merging a release PR, set `MARKETING_VERSION` in
`BlueToolFixupAPFSVerifyFixup.xcodeproj/project.pbxproj` to the release
version and add matching `## [X.Y.Z]` sections to both `CHANGELOG.md` and
`CHANGELOG.zh-CN.md`. The version may not be lower than the latest GitHub
Release; an equal version intentionally rebuilds and replaces that release's
assets. After merge, the GitHub Actions
workflow validates those inputs, runs the tests, builds Release and Debug
x86_64 kexts, uploads both ZIPs as workflow artifacts, and publishes the
corresponding GitHub Release. The workflow does not create or approve pull
requests and does not modify the version itself.

## OpenCore Installation

Copy the built `BlueToolFixupAPFSVerifyFixup.kext` to `EFI/OC/Kexts` and add it
under `Kernel -> Add`.

Keep the load order **`Lilu` → `BlueToolFixup` → `BlueToolFixupAPFSVerifyFixup`**.
This plug-in must load after `BlueToolFixup` so its page snapshot observes
`BlueToolFixup`'s modifications. Do not add `BTLEAdvFixup` unless you separately
need its Intel-specific functionality.

### Boot Arguments

- `-apfsverifyoff`: disable this plug-in through `Lilu`.
- `-apfsverifybeta`: bypass `Lilu`'s declared-range check for testing.
  It does not bypass the APFS hook's Darwin 23–25 requirement.

No boot arguments are required for normal use.

## Verify After Boot

Inspect hook status first:

```sh
ioreg -l -w0 | grep -E '"BlueToolFixupAPFSVerify(APFSHook|CodeSignHook)"'
```

Both `BlueToolFixupAPFSVerifyCodeSignHook` and
`BlueToolFixupAPFSVerifyAPFSHook` must report `1` for the full workaround to be
active. Seeing the kext in `kmutil showloaded` is not sufficient.

### Hook Status Values

| Value | Meaning |
| --- | --- |
| 0 | Not attempted |
| 1 | Installed |
| 2 | Disabled by boot argument |
| 3 | Symbol not found |
| 4 | Unsafe existing hook or entry |
| 5 | Unsupported short route |
| 6 | Hook installation failed |
| 7 | Unsupported kernel (outside Sonoma–Tahoe) |

### IORegistry Diagnostics

All counters use the `BlueToolFixupAPFSVerify` prefix:

| Property suffix | Meaning |
| --- | --- |
| `CodeSignHook`, `APFSHook` | Hook status values |
| `BluetoothDPages`, `BlueToolPages` | Current tracked patched-page counts |
| `PageOverflows` | Live count of unrecordable patched pages across both targets |
| `PageRecordUnrecorded` | Cumulative count of distinct patched pages that could not be recorded |
| `Calls` | All APFS verification calls, including pass-through calls |
| `CopyPreparations` | Private verification copies successfully prepared |
| `RestoredOverlaps` | Total tracked page overlaps restored in private copies |
| `CopySuccesses`, `CopyFailures` | Original verifier results for private-buffer calls |
| `BluetoothDOverlaps`, `BlueToolOverlaps` | Restored overlaps per target |
| `BluetoothDCopySuccesses`, `BlueToolCopySuccesses` | Successful APFS verification per target |
| `OriginalFallbacks` | Calls passed through without a private copy |
| `AllocationFailures` | Private-buffer allocation failures |
| `IdentityMismatches` | Vnode-generation or identity races detected |
| `CodeSignRevalidations` | Restored-page revalidation events |
| `CodeSignRestorations`, `CodeSignRestoreFailures` | Successful and unexpected-content restore events |
| `WatchdogEnabled` | `1` when the in-kext watchdog initialized successfully |
| `WatchdogState` | Runtime state: 0 disabled, 1 waiting for `bluetoothd`, 2 monitoring, 3 high footprint, 4 blocked by a connected device, 5 blocked by unknown state, 6 restart requested, 7 unsupported |
| `WatchdogConnectionState` | Active-device query result: 0 unknown, 1 none, 2 connected |
| `WatchdogActiveDevices`, `WatchdogIgnoredDevices`, `WatchdogUnknownDevices` | Recognized active `IOBluetoothDevice` nodes, filtered internal pseudo-serial nodes, and unrecognized nodes |
| `WatchdogBluetoothDKB` | Latest `bluetoothd` physical footprint in KiB |
| `WatchdogRestarts` | Number of `SIGKILL` requests issued for an over-threshold idle process |

Inspect the complete set:

```sh
ioreg -l -w0 | grep '"BlueToolFixupAPFSVerify'
```

*PageOverflows* is a live gauge and resets when an identity re-bind clears the
records. *PageRecordUnrecorded* delta-accumulates that gauge until the next
identity re-bind and then tracks the reset gauge. A non-zero current value means
that at least one patched page for the current file identity could not be
protected.

## Runtime/APFS Validation

After booting macOS 14.x, 15.x, or 26.x from a recoverable OpenCore EFI, run:

```sh
./Scripts/validate-macos-runtime.sh --stress-warn
```

The script checks x86_64 and macOS 14/15/26, requires both hook statuses to be `1`,
checks the signatures of `bluetoothd` and `BlueTool`, applies bounded WARN-level
memory pressure while rereading both targets, and saves before/after IORegistry
counters plus relevant logs to the Desktop.

`BlueToolFixup` patches `bluetoothd` pages in the vnode page cache, so
`codesign --verify /usr/sbin/bluetoothd` can report modified bytes even though the
sealed, read-only system volume is intact. The script accepts that state only
when Authenticated Root is enabled, `/` is an APFS sealed read-only mount,
`BlueToolFixup` is loaded, the target is on that root volume, and signature
metadata remains readable. Any other verification failure still blocks the test.

Save open work first; the stress phase can temporarily slow the machine. It does
not request CRITICAL memory pressure.

A conclusive APFS-path pass requires:

- `CopyPreparations`, `RestoredOverlaps`, `BluetoothDCopySuccesses`, and
  `BlueToolCopySuccesses` all increase;
- `CopyFailures` does not increase;
- both hook statuses remain `1`;
- both target executable signature checks pass or are classified as the verified
  sealed-root/`BlueToolFixup` in-memory case above.

If those counters do not increase, the result is **inconclusive**, not a pass:
the exercise did not demonstrate that a compressed verification block
overlapping a tracked patched page was reverified.

## bluetoothd Memory Leak And Watchdog

### Root Cause

On the reference machine (macOS 15.8.5, x86_64, Broadcom BCM20702A0 USB dongle,
firmware v16654 c8192, `BlueToolFixup 2.7.2`), `bluetoothd` grows to a
**Physical Footprint of 945 MB** after 6 days of uptime. `footprint -pid`
shows 941 MB of it as Dirty `MALLOC_TINY` pages across 950 regions, while RSS
stays at only 24.9 MiB because dirty pages sit in swap. Activity Monitor
reported 207,373 ports. The leak matches reports for `BlueToolFixup` +
`BrcmPatchRAM` stacks where `bluetoothd` polls a non-existent Wi-Fi interface
for coex status, leaking roughly 300 MB per day and growing port counts into
the hundreds of thousands. This kext only tracks 4 patched pages and does not
allocate user memory in `bluetoothd`, so the leak is in `BlueToolFixup` /
`bluetoothd` itself, not in the APFS verification path.

The coex-polling explanation is a hypothesis from those reports; the measured
facts are the footprint, the `MALLOC_TINY` dirty-page distribution, the low RSS,
and the port count. Restarting `bluetoothd` with `killall bluetoothd` drops the
footprint to about 5 MB, but it also disconnects every paired device, so a
manual restart is only safe while Bluetooth is idle.

### Fix: in-kext watchdog

There is no LaunchDaemon and no installation step. Watchdog activation is
not performed from Lilu's early `patcherLoaded` callback. The
`IOBluetoothFamily` kext-load callback resolves private symbols and registers
the `KAUTH_FILEOP_EXEC` listener immediately: that callback runs before
`launchd` starts `bluetoothd` (24.6.0 boot log: `IOBluetoothFamily` start at
17:59:11.562, `bluetoothd` at 17:59:13.35), so the first boot-time exec is
observed without walking the process list. Only a low-priority delayed
recurring worker is allocated there and its first poll runs asynchronously
with no startup grace period: the first poll may simply see an empty token
until `bluetoothd` execs, and the recurring 5-minute window covers startup
anyway, while confirmation already requires two consecutive high samples.
The exec-context callback uses only the path supplied by XNU, performs no
allocation or I/O, and atomically records the PID/generation token. Process
lookup and task reference acquisition happen later on the watchdog thread,
never inside `exec`. The task's physical footprint is read every 5 minutes
through dynamically resolved XNU symbols. When **all** of these hold, it sends
`SIGKILL` to the tracked process and launchd restarts `com.apple.bluetoothd`
through its existing `KeepAlive` job:

- physical footprint (not RSS) is strictly greater than 50 MiB
  (`51200` KiB), confirmed by two consecutive samples 5 minutes apart;
- IORegistry enumeration is complete and contains no active
  `IOBluetoothDevice` node;
- the only ignored node is the exact internal incoming-serial pseudo-device
  signature (`BTTTYName`, `DeviceType = Serial`, zero `ClassOfDevice`, zero
  `MaxACLPacketSize`). A partial or unfamiliar signature is treated as
  unknown, not as idle.

The connection guard is re-queried immediately before signalling. `Unknown`
can mean an iterator failure, an unrecognized `IOBluetoothDevice` shape, a
missing property, or an unavailable footprint. Any unknown state blocks the
restart and clears the high-footprint confirmation sequence.

### Private ABI fallback

The complete interface inventory, failure matrix, diagnostics, and
new-macOS porting checklist are in the
[Unstable ABI compatibility guide](docs/UNSTABLE_ABI_COMPATIBILITY.md)
(Chinese).

`proc_task`, `get_task_phys_footprint`, and `psignal` are private XNU
symbols, so the kext resolves them in the Bluetooth kext-load callback
rather than linking them statically. The watchdog does not depend on the
static `proc_iterate` at all: it has no symbol-table entry, so it could only
be reached by reverse-engineering the `_shutdown_sockets_on_interface`
tail-call byte pattern, which breaks whenever the kernel is rebuilt. That
initial scan has been removed. The watchdog is enabled only on the declared
Darwin 23–25 range and only when all three addresses resolve to plausible
kernel addresses.
If the Bluetooth kext callback never arrives, the watchdog remains deferred.
Listener registration failure, worker allocation failure, a missing
symbol, an invalid symbol address, an out-of-range footprint value, a failed
task reference, or an incomplete IORegistry walk disables or blocks only the
watchdog; the APFS/page workaround continues normally and no weak fallback
path sends a signal. If the kext is hot-loaded while `bluetoothd` is already
running, the watchdog waits for the next exec event (`WatchdogState = 1`).

Inspect the watchdog without reading kernel logs:

```sh
ioreg -l -w0 | grep -E 'BlueToolFixupAPFSVerifyWatchdog|BlueToolFixupAPFSVerifyWatchdogBluetoothDKB'
```

`WatchdogEnabled = 1` and `WatchdogState = 2` mean normal monitoring is
active; use `WatchdogConnectionState` for the current connection-guard
result. `WatchdogState = 7` means private symbols or another required
facility were unavailable and the watchdog safely disabled itself; `8` means
watchdog activation is deferred (waiting for the `IOBluetoothFamily`
kext-load callback).

### Verification

```sh
./Tests/run-host-tests.sh
```

The host tests cover the confirmation policy, pseudo-serial filtering,
unknown-state fail-closed behavior, and one-signal-per-process-generation
rule. They do not execute XNU private symbols or an actual Bluetooth link.
Before relying on automatic restart on every target OS, verify active
A2DP/HFP, classic HID, and BLE connections on macOS 14, 15, and 26 and
confirm that `WatchdogActiveDevices` is non-zero in each state.

## Limitations And Safety

- Host tests validate portable logic only; they do not emulate XNU, APFS, `Lilu`'s
  live trampoline generation, VM page-in, or real signature revalidation.
- The 72-byte Sonoma/Sequoia ABI and 80-byte Tahoe ABI were verified against
  Sonoma 14.6.1 (23G93), Sequoia 15.8.3 (24H241), and Tahoe 26.6.2 (25G83) Boot
  KCs.
- A supported build whose hooked functions do not use the expected frame-pointer prologue
  fails closed. A foreign patcher that starts with the same prologue, or with the
  same `FF 25` encoding as a `Lilu` route, cannot be distinguished from bytes alone;
  do not combine this kext with another non-`Lilu` patcher targeting either hook.
- Each target table holds at most 32 pages. Overflow is counted and never
  overwrites existing records; unrecorded pages are not protected.
- A verification buffer larger than 1 MiB is passed through unchanged. The cap is
  a conservative resource limit, not an asserted APFS maximum.
- The page table, private-buffer path, and hook lifecycle are implemented for
  x86_64 with 4 KiB pages only.
- The watchdog relies on undocumented XNU process symbols and
  `IOBluetoothFamily`'s IORegistry shape. Availability and semantics must be
  checked on every supported macOS major release; missing or unfamiliar data
  disables automatic restart rather than guessing.

## Project Layout

| Path | Role |
| --- | --- |
| `Sources/kern_start.cpp` | XNU/`Lilu` adapter, hook installation, IORegistry diagnostics, and in-kext watchdog |
| `Sources/kmod_info.cpp` | Explicit kext entry wiring and kmod_info metadata |
| `APFSVerifyPages.hpp` | Page snapshots, identity handling, overlap restoration |
| `APFSVerifyPageCapture.hpp` | `_cs_validate_page` state transitions |
| `APFSVerifyBuffer.hpp` | Private verification-buffer preparation |
| `APFSVerifyRuntime.hpp` | Shared orchestration and fallback behavior |
| `APFSVerifyKCSymbol.hpp` | Bounded Boot KC Mach-O fileset symbol lookup |
| `APFSVerifyArgs.hpp` | Canonical Sonoma/Sequoia/Tahoe vnop_verify layouts and runtime ABI selection |
| `APFSVerifyCompat.hpp`, `APFSVerifyHookPolicy.hpp` | Version and entry-routing policy |
| `APFSVerifyDiagnostics.hpp` | Hook status and atomic counters |
| `APFSVerifyWatchdog.hpp` | Host-tested watchdog confirmation policy and conservative `IOBluetoothDevice` classification |
| `docs/UNSTABLE_ABI_COMPATIBILITY.md` | Compatibility rules, fail-closed behavior, diagnostics, and porting checklist for every unstable interface |
| `Scripts/` | Dependency bootstrap, build, and runtime validation |
| `Tests/` | Host tests, plist metadata checks, and watchdog tests |

## References

- [Lilu kernel patcher (pinned commit)](https://github.com/acidanthera/Lilu/blob/05001c3997eb2d7f342ebf006068702732710e37/Lilu/Sources/kern_patcher.cpp)
- [BlueToolFixup 2.7.2](https://github.com/acidanthera/BrcmPatchRAM/blob/2.7.2/BrcmPatchRAM/BlueToolFixup.cpp)
- [BTLEAdvFixup reference implementation](https://github.com/retropineaple/ForbiddenItlwm/blob/main/BTLEAdvFixup/kern_start.cpp)
- [XNU 11417.140.69 vnode_if.h](https://github.com/apple-oss-distributions/xnu/blob/xnu-11417.140.69/bsd/sys/vnode_if.h)
- [XNU 11417.140.69 vfs_cluster.c](https://github.com/apple-oss-distributions/xnu/blob/xnu-11417.140.69/bsd/vfs/vfs_cluster.c)
- [XNU 11417.140.69 decmpfs.c](https://github.com/apple-oss-distributions/xnu/blob/xnu-11417.140.69/bsd/kern/decmpfs.c)
- [XNU 12377.121.6 vnode_if.h](https://github.com/apple-oss-distributions/xnu/blob/xnu-12377.121.6/bsd/sys/vnode_if.h)
- [XNU 12377.121.6 vfs_cluster.c](https://github.com/apple-oss-distributions/xnu/blob/xnu-12377.121.6/bsd/vfs/vfs_cluster.c)
