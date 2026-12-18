# BlueToolFixupAPFSVerifyFixup

**English** | [简体中文](README.zh-CN.md)

An independent Lilu kernel-extension prototype that works around code-signature
and APFS verification failures caused by BlueToolFixup's in-memory page patches
to `/usr/sbin/bluetoothd` and `/usr/sbin/BlueTool`.

> [!WARNING]
> This is a research prototype, not a production-ready kext. First test it from a
> recoverable OpenCore USB and keep a way to disable the new entry. Do not put it
> into a production EFI before live validation.

## At a Glance

| Item | Value |
| --- | --- |
| Supported system | macOS 14 Sonoma → macOS 26 Tahoe (Darwin 23–25), x86_64 only |
| Page size | 4 KiB |
| Binary-validation samples | Sonoma 14.6.1 (23G93), Sequoia 15.8.3 (24H241), Tahoe 26.6.2 (25G83) |
| Required runtime | Lilu 1.7.3 |
| Intended companion | BlueToolFixup 2.7.2 |
| Bundle identifier | `com.github.zjr-attention.BlueToolFixupAPFSVerifyFixup` |
| Load order | Lilu → BlueToolFixup → BlueToolFixupAPFSVerifyFixup |

This project does not replace BlueToolFixup and does not contain Intel HCI, BLE
advertising, or USB transport code. It does not fake a code-signature result or
APFS hash. Its goal is to give the unmodified verifiers the original bytes they
would have checked before BlueToolFixup patched them in memory.

## How It Works

### Code-signature validation

1. Hooks XNU `_cs_validate_page` through Lilu `routeMultipleLong()`.
2. Tracks only `/usr/sbin/bluetoothd` and `/usr/sbin/BlueTool`, using
   `(vnode_t address, vnode_vid)` as an opaque file identity. It never
   dereferences a stored vnode token or retains a vnode pointer.
3. Records the original and patched contents of changed pages, up to 32 pages per
   target. When a page still contains the recorded patched bytes, the wrapper
   temporarily restores the original page for signature validation.
4. Runs the complete downstream `_cs_validate_page` chain while holding the
   shared state lock, then records the final post-chain bytes. With the required
   load order, this snapshot includes BlueToolFixup's patches.
5. If a page matches neither the original nor the recorded patched image, the
   stale record is discarded and the unknown bytes are never promoted to a new
   "original" snapshot.

### APFS verification

1. Resolves the APFS `_apfs_vnop_verify` address from the Boot Kernel Collection
   during Lilu's early patcher callback, before the Boot KC symbol table may be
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
  minimum and `KernelVersion::Tahoe` as the maximum. Lilu rejects other kernel
  major versions with `Error::IncompatibleOS`.
- **Major-version support:** the APFS hook accepts Darwin majors 23, 24, and 25.
  There is no per-build allow-list or per-build prologue registration table.
- **ABI dispatch:** Sonoma and Sequoia use the 72-byte `VerifyArgsBase` layout.
  Tahoe uses the 80-byte `VerifyArgsTahoe` layout with `verifyKind` at offset
  `0x48`. The active hook selects the matching ABI and wrapper at runtime.
- **Entry safety:** a clean entry must start with the standard x86_64
  frame-pointer sequence `55 48 89 E5` (`push rbp; mov rbp, rsp`). The following
  stack-frame instructions may vary across builds. Existing Lilu medium and long
  `FF 25` routes are chainable; `E9` short routes and unknown entries are refused.
  Lilu still disassembles and relocates complete instructions when building the
  trampoline and fails the route safely if decoding fails.
- **Verification flags:** file-data buffers are rewritten only for flags `0`,
  `WITH_CONTEXT` (`2`), and the Sonoma–Tahoe mapped-data
  `WITH_CONTEXT | CONTEXT_FREE` (`6`). Tahoe's `PRECOMPUTED` path (`8` or `10`)
  contains precomputed verification data rather than file data and passes through
  unchanged, as do context-allocation and unknown combinations.

See [VALIDATION.md](VALIDATION.md) for the static audit, live evidence, and
remaining validation gaps.

## Build And Test

Requirements: macOS with Xcode command-line tools, `git`, and Python 3 for the
metadata test.

```sh
./Scripts/prepare-deps.sh
./Tests/run-host-tests.sh
./Scripts/build.sh
```

`Scripts/prepare-deps.sh` fetches pinned commits of Lilu 1.7.3 and MacKernelSDK.
`Scripts/build.sh` also invokes it, runs the sanitizer-backed host tests, builds
the Release x86_64 kext, ad-hoc signs it, and verifies the signature.

- Build log: `~/Desktop/BlueToolFixupAPFSVerifyFixup-build.log`
- Product: `Build/Products/Release/BlueToolFixupAPFSVerifyFixup.kext`

Set `BUILD_LOG` or `BUILD_PRODUCTS` to override those paths, or `CONFIGURATION`
to select another Xcode configuration.

## Automated Builds And Releases

The GitHub Actions workflow is defined in `.github/workflows/build-release.yml`.

- A pull request targeting `main` runs all host tests, builds and signs the
  x86_64 kext, verifies its metadata and signature, and uploads a workflow
  artifact. It does not create a release.
- After a merge or push to `main`, the same build creates a prerelease tagged
  `v<MARKETING_VERSION>-build.<run-number>` and uploads both the zipped kext and
  its `.sha256` file. The workflow can also be started manually with
  `workflow_dispatch`.
- Repository or organization settings must allow GitHub Actions to obtain a
  `contents: write` token for the release step
  (`Settings → Actions → General → Workflow permissions`).

## OpenCore Installation

Copy the built `BlueToolFixupAPFSVerifyFixup.kext` to `EFI/OC/Kexts` and add it
under `Kernel -> Add`:

| Field | Value |
| --- | --- |
| `BundlePath` | `BlueToolFixupAPFSVerifyFixup.kext` |
| `ExecutablePath` | `Contents/MacOS/BlueToolFixupAPFSVerifyFixup` |
| `PlistPath` | `Contents/Info.plist` |
| `Arch` | `x86_64` |
| `MinKernel` | `23.0.0` |
| `MaxKernel` | `25.99.99` |
| `Enabled` | `true` |

Keep the load order **Lilu → BlueToolFixup → BlueToolFixupAPFSVerifyFixup**.
This plug-in must load after BlueToolFixup so its page snapshot observes
BlueToolFixup's modifications. Do not add BTLEAdvFixup unless you separately
need its Intel-specific functionality.

### Boot Arguments

- `-apfsverifyoff`: disable this plug-in through Lilu.
- `-apfsverifybeta`: bypass Lilu's declared-range check for testing.
  It does not bypass the APFS hook's Darwin 23–25 requirement.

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
| `0` | Not attempted |
| `1` | Installed |
| `2` | Disabled by boot argument |
| `3` | Symbol not found |
| `4` | Unsafe existing hook or entry |
| `5` | Unsupported short route |
| `6` | Hook installation failed |
| `7` | Unsupported kernel (outside Sonoma–Tahoe) |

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

BlueToolFixup patches `bluetoothd` pages in the vnode page cache, so
`codesign --verify /usr/sbin/bluetoothd` can report modified bytes even though the
sealed, read-only system volume is intact. The script accepts that state only
when Authenticated Root is enabled, `/` is an APFS sealed read-only mount,
BlueToolFixup is loaded, the target is on that root volume, and signature
metadata remains readable. Any other verification failure still blocks the test.

Save open work first; the stress phase can temporarily slow the machine. It does
not request CRITICAL memory pressure.

A conclusive APFS-path pass requires:

- `CopyPreparations`, `RestoredOverlaps`, `BluetoothDCopySuccesses`, and
  `BlueToolCopySuccesses` all increase;
- `CopyFailures` does not increase;
- both hook statuses remain `1`;
- both target executable signature checks pass or are classified as the verified
  sealed-root/BlueToolFixup in-memory case above.

If those counters do not increase, the result is **inconclusive**, not a pass:
the exercise did not demonstrate that a compressed verification block
overlapping a tracked patched page was reverified.

## Limitations And Safety

- Host tests validate portable logic only; they do not emulate XNU, APFS, Lilu's
  live trampoline generation, VM page-in, or real signature revalidation.
- The 72-byte Sonoma/Sequoia ABI and 80-byte Tahoe ABI were verified against
  Sonoma 14.6.1 (23G93), Sequoia 15.8.3 (24H241), and Tahoe 26.6.2 (25G83) Boot
  KCs. The 14 and 26 paths have not yet been live-tested on their target systems.
- A supported build whose hooked functions do not use the expected frame-pointer prologue
  fails closed. A foreign patcher that starts with the same prologue, or with the
  same `FF 25` encoding as a Lilu route, cannot be distinguished from bytes alone;
  do not combine this kext with another non-Lilu patcher targeting either hook.
- Each target table holds at most 32 pages. Overflow is counted and never
  overwrites existing records; unrecorded pages are not protected.
- A verification buffer larger than 1 MiB is passed through unchanged. The cap is
  a conservative resource limit, not an asserted APFS maximum.
- The page table, private-buffer path, and hook lifecycle are implemented for
  x86_64 with 4 KiB pages only.

## Project Layout

| Path | Role |
| --- | --- |
| `Sources/kern_start.cpp` | XNU/Lilu adapter, hook installation, IORegistry diagnostics |
| `Sources/kmod_info.cpp` | Explicit kext entry wiring and `kmod_info` metadata |
| `APFSVerifyPages.hpp` | Page snapshots, identity handling, overlap restoration |
| `APFSVerifyPageCapture.hpp` | `_cs_validate_page` state transitions |
| `APFSVerifyBuffer.hpp` | Private verification-buffer preparation |
| `APFSVerifyRuntime.hpp` | Shared orchestration and fallback behavior |
| `APFSVerifyKCSymbol.hpp` | Bounded Boot KC Mach-O fileset symbol lookup |
| `APFSVerifyArgs.hpp` | Canonical Sonoma/Sequoia/Tahoe `vnop_verify` layouts and runtime ABI selection |
| `APFSVerifyCompat.hpp`, `APFSVerifyHookPolicy.hpp` | Version and entry-routing policy |
| `APFSVerifyDiagnostics.hpp` | Hook status and atomic counters |
| `Scripts/` | Dependency bootstrap, build, and runtime validation |
| `Tests/` | Host tests and plist metadata checks |
| `VALIDATION.md` | Detailed validation history and evidence |

## References

- [Lilu kernel patcher (pinned commit)](https://github.com/acidanthera/Lilu/blob/05001c3997eb2d7f342ebf006068702732710e37/Lilu/Sources/kern_patcher.cpp)
- [BlueToolFixup 2.7.2](https://github.com/acidanthera/BrcmPatchRAM/blob/2.7.2/BrcmPatchRAM/BlueToolFixup.cpp)
- [BTLEAdvFixup reference implementation](https://github.com/retropineaple/ForbiddenItlwm/blob/main/BTLEAdvFixup/kern_start.cpp)
- [XNU 11417.140.69 `vnode_if.h`](https://github.com/apple-oss-distributions/xnu/blob/xnu-11417.140.69/bsd/sys/vnode_if.h)
- [XNU 11417.140.69 `vfs_cluster.c`](https://github.com/apple-oss-distributions/xnu/blob/xnu-11417.140.69/bsd/vfs/vfs_cluster.c)
- [XNU 11417.140.69 `decmpfs.c`](https://github.com/apple-oss-distributions/xnu/blob/xnu-11417.140.69/bsd/kern/decmpfs.c)
- [XNU 12377.121.6 `vnode_if.h`](https://github.com/apple-oss-distributions/xnu/blob/xnu-12377.121.6/bsd/sys/vnode_if.h)
- [XNU 12377.121.6 `vfs_cluster.c`](https://github.com/apple-oss-distributions/xnu/blob/xnu-12377.121.6/bsd/vfs/vfs_cluster.c)
