# Validation report

Date: 2026-12-08

## Passed on this source revision (review7 source; host-side only)

- `Tests/run-host-tests.sh`
  - `APFSVerifyPages`: passed
  - `APFSVerifyKCSymbol`: passed
  - `APFSVerifySequoiaABI`: layout assertions passed (host x86_64)
  - `APFSVerifyRuntime`: passed
- Host tests compile with C++17, `-Wall -Wextra -Werror`, AddressSanitizer, and UndefinedBehaviorSanitizer.
- Runtime tests cover private-buffer isolation for default flags `0`, `WITH_CONTEXT` flags `2`, and mapped-data `WITH_CONTEXT | CONTEXT_FREE` flags `6`; pass-through for `CONTEXT_ALLOC` (`1`), standalone `CONTEXT_FREE` (`4`), and unknown flags; allocation fallback; oversized-buffer pass-through without allocation; vnode-generation mismatch; identity changes during allocation; and code-signature revalidation ordering.
- Sequoia XNU 11417.140.69 declares `VNODE_VERIFY_DEFAULT=0`, `CONTEXT_ALLOC=1`, `WITH_CONTEXT=2`, and `CONTEXT_FREE=4`. `decmpfs.c` uses flags `0` with a non-null uncompressed-data buffer. The `vfs_cluster.c` mapped-data fallback starts at `CONTEXT_FREE` and ORs in `WITH_CONTEXT` after mapping the file-data buffer, producing flags `6`. The adapter therefore rewrites private copies only for file-data flags `0`, `2`, and `6`; standalone `4`, context-allocation `1`, and unknown combinations pass through. These source references are the matching Sequoia XNU line, not a claim that the public source tag is an exact source snapshot of build 24H241.

- Page tests cover all-or-nothing restoration across multiple patched pages in one APFS verification range.
- `plutil -lint Resources/Info.plist`: passed.
- `plutil -lint BlueToolFixupAPFSVerifyFixup.xcodeproj/project.pbxproj`: passed.
- `sh -n Scripts/prepare-deps.sh Scripts/build.sh Tests/run-host-tests.sh`: passed.
- `bash -n Scripts/validate-macos-runtime.sh`: passed.
- `Scripts/build.sh` now runs the host-test suite before invoking Xcode and stops if any host test fails.
- Dependency bootstrap pins both Lilu and MacKernelSDK to exact commits and verifies the checked-out commit before reuse.
- The early-address route request was checked against the pinned Lilu 1.7.3 source: `routeMultipleInternal()` leaves `from` intact when `symbol == nullptr`, then calls `routeFunctionInternal()` with the loaded `kinfos[id]`, which is required for medium/slotted route chaining.
- Route policy is enforced by production hook installation. `FF 25` Lilu long/medium routes are chainable; `E9` short routes and unknown/foreign detours fail closed. A clean entry is accepted only when its exact supported-build prologue matches the bytes below.
- **Clean-entry prologue recognition fixed and regression-tested:** review3 classified every non-`E9`/`FF 25` prologue as `Unknown`, which also rejected untouched functions. The supplied 24H241 KC contains `_cs_validate_page` bytes `55 48 89 E5 41 57 41 56 53 48 83 EC 18` at `0xffffff80009554f0` (KC file offset `0x7554f0`) and `_apfs_vnop_verify` bytes `55 48 89 E5 41 57 41 56 41 55 41 54 53 48 83 EC 68` at `0xffffff800305138c` (KC file offset `0x2f5138c`). `classifySupportedEntry()` now recognizes only these exact clean signatures as `None`; it still rejects other unrecognized prologues. This intentionally makes clean-entry recognition specific to macOS 15.8.3 build 24H241. Other Sequoia builds with different entry bytes fail closed until their signatures are independently validated and added.
- **24H241 target-binary ABI validation completed** against the supplied `BootKernelExtensions.kc` (APFS fileset version `2332.140.13`; Boot KC SHA-256 `de0a024929af4cb287b0933a8ef854e137b08d7fdb1c2c3fe1d1348904dbeb9c`). The VFS `_VNOP_VERIFY` wrapper at `0xffffff80006020a0` reserves a 0x48-byte argument record and writes: descriptor at 0x00, vnode at 0x08, offset at 0x10, buffer at 0x18, buffer size at 0x20, verify-block-size pointer at 0x28, verify-context pointer at 0x30, flags at 0x38, and context at 0x40. APFS `_apfs_vnop_verify` at `0xffffff800305138c` reads offsets 0x08, 0x10, 0x18, 0x20, 0x28, 0x30, and 0x38 directly from the argument pointer.
- **APFS vnode-operation binding confirmed** in `_apfs_vnodeop_entries` at `0xffffff80031ad0e0`: entry 51 contains `_vnop_verify_desc` (`0xffffff80011982b8`) and `_apfs_vnop_verify` (`0xffffff800305138c`). `_apfs_vnodeop_opv_desc` points to this entries array, and `_apfs_vnodeop_opv_desc_list` includes that descriptor. This closes the operation-registration check for the main APFS vnode operation vector.
- The descriptor field at offset 0 is a `struct vnodeop_desc *`; the context at offset 0x40 is supplied by `_VNOP_VERIFY`. The 72-byte adapter's field offsets therefore match the actual 24H241 dispatch boundary, not merely the public header layout.
- The APFS `KextInfo` path ending in `Contents/MacOS/apfs` is retained as a `.kext` MachInfo marker. In the pinned Lilu commit `05001c3997eb2d7f342ebf006068702732710e37`, `MachInfo::init()` uses in-memory Kernel Collection initialization and returns before filesystem lookup when the object is a `.kext` in KC mode. Therefore the absence of that legacy executable path on Sequoia does not itself prevent APFS MachInfo initialization; Lilu matches the loaded kext by bundle identifier and validates its current binary UUID.

## Mature implementation reference and deliberate differences

The page-capture plus APFS-private-buffer design follows BTLEAdvFixup's established workaround for the same class of BlueToolFixup/APFS integrity failure. The current upstream APFS hook passes through flags other than `0` and `2`; this project additionally accepts Sequoia XNU's mapped-buffer `6` path, based on `vfs_cluster.c` where `CONTEXT_FREE` is combined with `WITH_CONTEXT` after a mapped data buffer is supplied. This is a reasoned extension, not a claim that upstream has already runtime-tested flag `6` for this exact APFS build. It must be validated by the live per-target `BlueToolFixupAPFSVerifyBluetoothDCopySuccesses` and `BlueToolFixupAPFSVerifyBlueToolCopySuccesses` counters.

## Target-Mac build evidence

- The user supplied target-Mac logs for review4 and review5 on 2026-12-08. Both logs show all four host-test suites passing and Xcode Release `x86_64` compile/link succeeding with macOS SDK 26.2 and deployment target macOS 15.0.
- The supplied review5 command used `CODE_SIGNING_ALLOWED=NO` and ended at `** BUILD SUCCEEDED **`; it validates compile/link, but does not show the build script's ad-hoc signing and signature-verification stage.
- Review5 adds `containsImageRange()` and regression tests to ensure 17-byte hook prologue reads cannot cross the loaded APFS image boundary.
- Review6 adds explicit support for the Sequoia XNU mapped file-data flag combination `WITH_CONTEXT | CONTEXT_FREE` (6), adds direct coverage for default flags (0), and retains pass-through tests for context-allocation, standalone context-free, and unknown flags. The flag policy is derived from XNU 11417.140.69; the supplied 24H241 APFS dispatch binary independently confirms the flags-field offset (0x38), not every flag's source-level semantics.
- Review7 adds `BlueToolFixupAPFSVerifyCopySuccesses`, `BlueToolFixupAPFSVerifyCopyFailures`, per-target overlap/success counters for `bluetoothd` and `BlueTool`, and `BlueToolFixupAPFSVerifyOriginalFallbacks`. The success/failure counters are updated only after the original APFS verifier returns from a private-copy call, so a positive success delta proves the original verifier accepted the restored private buffer. Runtime unit tests cover both successful and failing original-verifier returns.

## Not performed

- Xcode build of review7 against the target Mac's macOS 26.2 SDK, Lilu 1.7.3, and MacKernelSDK.
- Ad-hoc code signing and signature verification of review7.
- KEXT load test, OpenCore injection test, live Lilu route-chain test, APFS verification rescue test, and long-uptime Bluetooth stability test.
- Static disassembly, operation-vector registration, and the exact clean-entry prologues have been verified against the exact 24H241 Boot KC. Live dispatch behavior, actual hook installation, and the private-buffer rescue path have not been tested at runtime.

## Safety gate

Do not install this KEXT in the production EFI. First build and sign review7 on the target Mac, then test from a recoverable OpenCore USB. Both `BlueToolFixupAPFSVerifyCodeSignHook` and `BlueToolFixupAPFSVerifyAPFSHook` must report `1`; that still proves installation only, not that the private APFS verification buffer is ABI-correct or that the hash-mismatch scenario is resolved.


## One-shot live macOS test

Run `Scripts/validate-macos-runtime.sh --stress-warn` on the target Mac after installing the test KEXT through a recoverable OpenCore EFI. The script is pinned to macOS 15.8.3 (24H241) x86_64, checks both hook statuses, checks the on-disk code signatures of both target executables, applies up to 20 seconds of real WARN-level memory pressure while rereading the target files, then captures counters and kernel verification logs. Save open work first. It does not request CRITICAL pressure.

The strongest positive evidence is a simultaneous increase in `BlueToolFixupAPFSVerifyCopyPreparations`, `BlueToolFixupAPFSVerifyRestoredOverlaps`, `BlueToolFixupAPFSVerifyBluetoothDCopySuccesses`, and `BlueToolFixupAPFSVerifyBlueToolCopySuccesses`, with no increase in `BlueToolFixupAPFSVerifyCopyFailures`. This proves the APFS verifier was actually called with a private copy containing restored original bytes and returned success. Merely seeing `BlueToolFixupAPFSVerifyCalls` increase is not enough. If no restored-overlap success is observed, the run is inconclusive and must not be called a successful APFS behavior test.


## Review8 metadata correction

- Corrected the IOKit personality key from the invalid `IOClassCategory` spelling to `IOMatchCategory`.
- Added `OSBundleRequired = Root` for the boot-time Lilu plug-in KEXT.
- Added a Python plist metadata test to the host test runner so these fields are checked independently of C++ compilation.
- These changes address concrete bundle metadata defects, but do not by themselves prove OpenCore injection or successful runtime loading.

## Review9 KEXT entry-wiring correction

- Root cause: Xcode's kernel-extension generator produced a `*_info.c` with placeholder `kmod_info` metadata (`name = com.company.driver.modulename`, `version = 1.0`) and `_realmain` / `_antimain` set to `0`. The kernel calls `kmod_info.start`, which is the `libkmod` `__start` stub; that stub reads `_realmain`, finds it null, and returns `KERN_SUCCESS` immediately, so `BlueToolFixupAPFSVerifyFixup_kern_start` (and thus `apfsVerifyFixupStart()`) was never invoked. The deployed KEXT therefore loaded but never installed its hooks.
- Fix: disabled the generator (`GENERATE_KERNEL_MODULE_INFO_FILE = NO` in both Debug and Release target configurations) and added `Sources/kmod_info.cpp`, which declares the real `kmod_info` (`name = com.bluetoolfixup.apfsverifyfixup`, `version = 1.0.0`, `start` / `stop` = the `libkmod` stubs) and sets `_realmain` / `_antimain` to `BlueToolFixupAPFSVerifyFixup_kern_start` / `BlueToolFixupAPFSVerifyFixup_kern_stop`. This mirrors the binary layout of a known-good Lilu plug-in (BlueToolFixup 2.7.2), whose `__realmain` / `__antimain` point at its `kern_start` / `kern_stop`.
- Verified on the rebuilt Release product: `kmod_info.name` / `version` are correct; `kmod_info.start` / `stop` point at the `__start` / `__stop` stubs; `__realmain` / `__antimain` are non-zero and resolve to `_BlueToolFixupAPFSVerifyFixup_kern_start` / `_BlueToolFixupAPFSVerifyFixup_kern_stop`; the `DerivedSources` directory no longer contains a generated `info.c`.
- This is a static binary-layout verification. It establishes that the entry-wiring defect is fixed and the dispatch chain is now intact, but it does not by itself prove OpenCore injection, Lilu route chaining, or the APFS private-buffer rescue path at runtime. The one-shot live macOS test below remains required before any production use.

## Review10 version-compatibility alignment (BlueToolFixup parity)

- `ADDPR(config)` now declares `KernelVersion::Monterey` … `KernelVersion::Tahoe`, identical to BlueToolFixup 2.7.2, plus a `-apfsverifybeta` boot argument mirroring `-btlfxbeta`. Lilu's `shouldLoad()`/`compatibleKernel()` enforce the range; beta systems can force-enable.
- New `APFSVerifyCompat.hpp` centralises the compatibility policy: declared range constants, a Sequoia build allow-list (`isVerifiedSequoiaBuild`, currently only `24H241` = macOS 15.8.3), and `apfsVerifyAllowedOnKernel()`. `static_assert`s tie the constants to the `ADDPR(config)` declaration so the two cannot drift silently.
- `installAPFSVerifyHook()` now reads `kern.osversion` (`readKernelBuildNumber()` in `Sources/kern_start.cpp`) and refuses the APFS hook with the new `HookStatus::UnsupportedKernel` (7) on any kernel outside the allow-list. The `_cs_validate_page` page-tracking hook is version-agnostic and installs across the full declared range. The build-number parse fails closed: any unreadable/malformed `kern.osversion` yields 0, which is not in the allow-list.
- The kernel-side changes (`sysctl`, `getKernelVersion()`) are XNU/Lilu dependent and are not covered by host tests; the host-test suite additionally static-checks that `Sources/kern_start.cpp` keeps the Monterey/Tahoe declaration and the beta boot-arg (`Tests/test_kext_metadata.py`).
- Not performed: Xcode compile/link of this revision, ad-hoc signing, and any runtime test on Monterey→Sonoma or Tahoe. The claim "the plug-in loads on Monterey→Tahoe" is a declaration-parity claim, not a runtime-verified one; only the APFS-hook gate logic is unit-testable on the host.

## Review11 per-version ABI dispatch (BlueToolFixup/BTLEAdvFixup style)

- New `APFSVerifyArgs.hpp` branches the `vnop_verify` argument layout per kernel version, mirroring BTLEAdvFixup's macro-branched `VerifyArgs`: `VerifyArgsBase` (72 bytes, Sonoma→Sequoia, every offset independently verified against the 24H241 Boot KC via `APFSVerifySequoiaABI.hpp`) and `VerifyArgsTahoe` (80 bytes, adds macOS 26's trailing `verifyKind` at offset 0x48). The Tahoe layout is inferred from upstream BTLEAdvFixup, not from a target binary; it must be re-validated per build before any Tahoe load test.
- `runApfsVerify()` now takes a `flagsSupported` predicate computed by `supportsFileDataVerificationFlagsForKernel(flags, kernelMajor)`: Sequoia+ (Darwin ≥ 24) keeps the mapped-data `WITH_CONTEXT | CONTEXT_FREE` (6) path; older kernels accept only `0`/`2` and pass everything else through unchanged. `Sources/kern_start.cpp` computes the predicate from `getKernelVersion()` at hook entry.
- Host tests: `test_sequoia_abi.cpp` asserts both layouts' sizes and all shared field offsets; `test_runtime.cpp` adds `testKernelVersionFlagPolicy()` covering the per-version allow-lists (including flags 6 pass-through on a simulated Sonoma kernel with a matching page record) and routes every existing call through the new predicate.
- The kernel-side predicate wiring (`getKernelVersion()` at hook entry) is XNU/Lilu dependent and syntax-checked only; it is not covered by host tests. No runtime test on Sonoma or Tahoe has been performed.

## Review12 live-runtime confirmation and unrecorded-page accounting

- **Live runtime confirmation on the target Mac (2026-12-15 → 2026-12-17, up 2d 3h).** The previously deployed `APFSVerifyFixup.kext` (older `com.apfsverify.fixup` build, page-tracking + APFS hooks) is loaded on macOS 15.8.3 (24H241) x86_64 with Lilu 1.7.3 and BlueToolFixup 2.7.2, and the IORegistry root publishes all 21 counters. Observed steady state: `CodeSignHook = 1`, `APFSHook = 1`, `BluetoothDPages = 4`, `BlueToolPages = 1`, `PageOverflows = 0`, `CodeSignRevalidations = 25`, `CodeSignRestorations = 25`, `CodeSignRestoreFailures = 0`, `CopyPreparations = 25`, `RestoredOverlaps = 25`, `CopySuccesses = 25`, `CopyFailures = 0`, `BluetoothDOverlaps = 25`, `BluetoothDCopySuccesses = 25`, `BlueToolOverlaps = 0`, `AllocationFailures = 0`, `IdentityMismatches = 0`, `Calls ≈ 9.45M` with the remainder passing through as `OriginalFallbacks`. This satisfies the strongest positive-evidence criteria from the one-shot live test for the bluetoothd path (restored overlap → private copy → APFS accepted) and demonstrates the `_cs_validate_page` rescue path live for the first time. `BlueToolOverlaps = 0` means no compressed APFS verification block overlapping a tracked BlueTool patched page has been observed yet; per the README that keeps the BlueTool side of the APFS-path claim inconclusive, not failed — `dd`-driven page-in of `/usr/sbin/BlueTool` under WARN pressure is the remaining exercise (`Scripts/validate-macos-runtime.sh --stress-warn`).
- **Naming note for the redeploy.** The live-loaded bundle is the older `com.apfsverify.fixup` product; the review-repo product is `BlueToolFixupAPFSVerifyFixup.kext` (`com.bluetoolfixup.apfsverifyfixup`), whose 21 published keys use the `BlueToolFixupAPFSVerify…` prefix matching `Scripts/validate-macos-runtime.sh`. The two binaries publish the same counter semantics under different key prefixes; do not mix the two bundles in one EFI and expect one set of keys.
- **New cumulative counter `BlueToolFixupAPFSVerifyPageRecordUnrecorded`.** `PageOverflows` is a live gauge (current unrecordable distinct pages, reset when an identity re-bind discards records), so a transient overflow could be missed between two `ioreg` reads. The gauge is now delta-accumulated into a monotonic cumulative counter via `accountOverflowDelta()` in `APFSVerifyPages.hpp`; a non-zero value proves at least one patched page was never protectable. Host coverage: `testUnrecordedAccounting()` (delta accumulation, repeated publishes, identity re-bind reset) and `testFullTableRemainsSafe()` (full-capacity table still restores tracked pages safely). The runtime collector snapshots the new key and fails on regression.
- **Hook-installation handshake made explicitly atomic.** `gCodeSignHookInstalled` / `gAPFSLoadPending` / `gAPFSHookAttempted` and `gAPFSLoadedAddress` / `gAPFSLoadedSize` are now accessed through acquire/release atomics (`loadFlagAtomic` / `storeFlagAtomic` / `__atomic_exchange_n` for the once-only `gAPFSHookAttempted` claim). The codesign-hook-installed ↔ APFS-load-pending deferral could otherwise interleave across the Lilu patcher-load and kext-load callback threads; the exchange also guarantees `installAPFSVerifyHook()` runs exactly once even if both paths race.
- **Rebuilt and signed on the target Mac.** `Scripts/build.sh` passed all five host suites, compiled Release x86_64 against macOS SDK 26.2, ad-hoc signed, and verified the signature. Static binary check of the fresh product: `__realmain` → `_BlueToolFixupAPFSVerifyFixup_kern_start` (0x2ce1), `__antimain` → `_BlueToolFixupAPFSVerifyFixup_kern_stop` (0x2e9e), the new `BlueToolFixupAPFSVerifyPageRecordUnrecorded` key string present, `kmod_info` entry wiring intact.
- Not performed: reboot with the fresh review12 product, and the `--stress-warn` exercise that must yet demonstrate BlueTool private-copy successes. The safety gate is unchanged — first live load of the fresh build should use a recoverable OpenCore EFI.
