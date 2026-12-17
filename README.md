# BlueToolFixupAPFSVerifyFixup

Independent Lilu plug-in prototype for the APFS integrity failure caused by in-memory code-page patches in `bluetoothd` and `BlueTool`.

**Target:** macOS Sequoia 15.x, Intel x86_64, 4 KiB pages. The intended baseline is Sequoia 15.8.3 (24H241), Lilu 1.7.3, and BlueToolFixup 2.7.2. The build bootstrap pins Lilu 1.7.3 source to upstream commit `05001c3997eb2d7f342ebf006068702732710e37`; upstream does not expose a Git ref named `1.7.3`.

**Supported kernel range:** Monterey (21) → Tahoe (25), identical to BlueToolFixup 2.7.2's `ADDPR(config)` declaration. The `_cs_validate_page` page-tracking hook loads across that whole range. The APFS `_apfs_vnop_verify` hook remains restricted to build-verified Sequoia kernels (currently only 15.8.3 / 24H241); on other kernels in range it is explicitly disabled with `BlueToolFixupAPFSVerifyAPFSHook = 7` (UnsupportedKernel) while page tracking keeps working. See "Version compatibility" below.

## What the plug-in does

1. Hooks XNU `_cs_validate_page` through Lilu `routeMultipleLong()`.
2. Recognises exactly `/usr/sbin/bluetoothd` and `/usr/sbin/BlueTool` and tracks them in separate state tables.
3. Uses `(vnode_t address, vnode_vid)` as an opaque vnode identity. It never dereferences a stored vnode token and never retains a vnode pointer.
4. On code-signature revalidation, restores a page only when it matches the previously recorded patched image. If the page instead matches the previously recorded original image, it is accepted as already clean. If it matches neither, the stale record is discarded and the page is not promoted to a new original snapshot.
5. Calls the complete downstream `_cs_validate_page` chain while holding the shared state lock. With the plug-in loaded after BlueToolFixup, its post-chain snapshot includes BlueToolFixup's modifications.
6. Resolves APFS `_apfs_vnop_verify` from the Boot Kernel Collection during Lilu's early patcher-load callback, before the Boot KC symbol table may be jettisoned. At APFS load, it validates that the early address belongs to the loaded APFS image.
7. Hooks APFS verification and makes a private copy of the verification buffer. It restores original bytes only if **every recorded patched-page overlap intersecting that verification range still matches**. A mismatch on any overlapping patched page aborts the entire buffer rescue; it never partially restores a multi-page verification range.
8. Calls the original APFS verifier with the copied arguments and copied buffer. The live buffer and executable pages are not modified by the APFS hook.
9. If allocation fails, or identity/state checks fail, it passes the untouched arguments to the original verifier. This is fail-open for system stability, not a guarantee that the APFS hash check will succeed.
10. Publishes counters and hook status through IORegistry from a thread call, not directly from the verification hooks.

## Load order

In OpenCore `Kernel -> Add`, load **BlueToolFixup before BlueToolFixupAPFSVerifyFixup**. BlueToolFixupAPFSVerifyFixup must be later so its `_cs_validate_page` wrapper observes the final page after BlueToolFixup's wrapper has applied its patches. Keep the existing Lilu dependency and ensure Lilu itself loads before both plug-ins.

This plug-in does not replace BlueToolFixup and does not contain Intel HCI, BLE advertising, or USB transport code. It is intended to be used alongside BlueToolFixup for the Broadcom controller configuration under investigation.

## Build

The Xcode project expects the Lilu and MacKernelSDK source trees. `prepare-deps.sh` fetches exact pinned commits for Lilu 1.7.3 and MacKernelSDK. It deliberately does not use `git clone --branch 1.7.3`, because that ref does not exist upstream.

```sh
cd BlueToolFixupAPFSVerifyFixup
./Scripts/prepare-deps.sh
./Tests/run-host-tests.sh
./Scripts/build.sh
```

`Scripts/build.sh` runs the sanitizer-backed host tests first, then writes the Xcode build and signing output to `~/Desktop/BlueToolFixupAPFSVerifyFixup-build.log`, ad-hoc signs the resulting bundle, verifies that signature, and prints the KEXT product path on success. A failed host test stops before Xcode is invoked.

Equivalent direct Xcode build command:

```sh
xcodebuild \
  -project BlueToolFixupAPFSVerifyFixup.xcodeproj \
  -target BlueToolFixupAPFSVerifyFixup \
  -configuration Release \
  -sdk macosx \
  -arch x86_64 \
  CODE_SIGNING_ALLOWED=NO \
  build
```

The resulting product is `BlueToolFixupAPFSVerifyFixup.kext` under Xcode's build products directory. This project is x86_64-only and declares the Monterey → Tahoe supported kernel range (see "Version compatibility").

## Version compatibility

Version support follows the same model as BlueToolFixup 2.7.2:

1. **Declared range.** `ADDPR(config)` declares `KernelVersion::Monterey` … `KernelVersion::Tahoe`, exactly matching BlueToolFixup. Lilu's `shouldLoad()` / `compatibleKernel()` reject anything outside that range with `Error::IncompatibleOS`, and a `-apfsverifybeta` boot argument (mirroring BlueToolFixup's `-btlfxbeta`) force-enables on unsupported/beta systems.
2. **Runtime dispatch.** The `_cs_validate_page` page-tracking hook is version-agnostic — it wraps whichever kernel runs and only matches `/usr/sbin/bluetoothd` and `/usr/sbin/BlueTool` by vnode path — so it is active across the whole declared range.
3. **APFS hook build gate.** The `_apfs_vnop_verify` hook depends on the Darwin-24-verified `SequoiaVerifyArgs` layout (0x48-byte argument record) and on entry prologues extracted from a specific Boot Kernel Collection. It is therefore gated by `APFSVerifyCompat.hpp`: it installs only on Sequoia (Darwin 24) builds whose build number is in the verified-build allow-list (currently `24H241` = macOS 15.8.3). On any other in-range kernel the APFS hook publishes `HookStatus::UnsupportedKernel` (7) and is never installed; the page-tracking hook remains active.
4. **Per-version ABI dispatch (BlueToolFixup/BTLEAdvFixup style).** The `vnop_verify` argument struct is version-branched in `APFSVerifyArgs.hpp` instead of being pinned to one build: `VerifyArgsBase` (72 bytes) covers Sonoma→Sequoia, `VerifyArgsTahoe` (80 bytes) adds macOS 26's trailing `verifyKind` field. The shared field offsets (`desc`…`flags`, 0x00–0x38) are identical across these kernels; only the Sequoia layout has been independently verified against a target binary (24H241 Boot KC) — the Sonoma and Tahoe layouts are inferred from the matching XNU lines / upstream BTLEAdvFixup and must be re-validated per build before use. The file-data flags allow-list is likewise dispatched per kernel (`supportsFileDataVerificationFlagsForKernel()`): Sequoia+ accepts the mapped-data `WITH_CONTEXT | CONTEXT_FREE` (6) path; older kernels accept only `0`/`2` and pass everything else through. `runApfsVerify()` is a template over the argument layout so both versions share one orchestration.
5. **Extending support to another Sequoia build.** Extract that build's `_cs_validate_page` and `_apfs_vnop_verify` original prologues from its `BootKernelExtensions.kc`, add them to `APFSVerifyHookPolicy.hpp`, register the build number in `APFSVerifyCompat.hpp`'s `isVerifiedSequoiaBuild()`, and re-validate on a recoverable OpenCore USB before use.

### KEXT module entry wiring

Xcode's kernel-extension product type normally auto-generates a `*_info.c` that declares the `kmod_info` structure. That generator is disabled here (`GENERATE_KERNEL_MODULE_INFO_FILE = NO` in both target build configurations), and the wiring is provided by `Sources/kmod_info.cpp` instead. The auto-generated file used placeholder metadata (`com.company.driver.modulename` / `1.0`) and left `_realmain` / `_antimain` at `0`; because the `libkmod` `__start` / `__stop` stubs dispatch through those pointers, the kernel would call `kmod_info.start`, land in the stub, see a null `_realmain`, and return `KERN_SUCCESS` without ever running the plug-in's `pluginStart()` (and therefore `apfsVerifyFixupStart()`). `Sources/kmod_info.cpp` supplies the correct `kmod_info` (`name` = the bundle identifier `com.bluetoolfixup.apfsverifyfixup`, `version` = `1.0.0`, `start` / `stop` = the `libkmod` stubs) and sets `_realmain` / `_antimain` to the real Lilu entry points `BlueToolFixupAPFSVerifyFixup_kern_start` / `BlueToolFixupAPFSVerifyFixup_kern_stop`, matching the layout of a working Lilu plug-in such as BlueToolFixup.

## Boot argument

- `-apfsverifyoff`: disable this plug-in through Lilu's normal plug-in configuration.
- `-apfsverifybeta`: force-enable on systems outside the declared kernel range (same role as BlueToolFixup's `-btlfxbeta`). Note this bypasses only Lilu's range check; the APFS hook's build allow-list still applies and fails closed.

No `keepsyms=1` requirement is imposed. If symbols are retained, the APFS hook uses Lilu's symbol-name `routeMultipleLong()` path. Without retained symbols, it uses the early Boot KC address but still calls `routeMultipleLong()` with the loaded APFS `MachInfo` index, allowing Lilu to chain medium/slotted routes through its address-slot mechanism. Short `E9` routes and unknown/unrecognised prologues are refused for both hooked functions. Clean entries are accepted only when their exact 24H241 original prologue matches; other Sequoia builds fail closed until their entry signatures are independently validated. On kernels outside the APFS build allow-list (Monterey→Sonoma, Tahoe, or unlisted Sequoia builds) the APFS hook is not even attempted and reports status 7 (UnsupportedKernel), matching the fail-closed policy; the `_cs_validate_page` hook still installs across the full declared Monterey→Tahoe range.

## IORegistry diagnostics

The plug-in publishes these properties on the IORegistry root:

- `BlueToolFixupAPFSVerifyCodeSignHook`
- `BlueToolFixupAPFSVerifyAPFSHook`
- `BlueToolFixupAPFSVerifyBluetoothDPages`
- `BlueToolFixupAPFSVerifyBlueToolPages`
- `BlueToolFixupAPFSVerifyPageOverflows`
- `BlueToolFixupAPFSVerifyPageRecordUnrecorded`
- `BlueToolFixupAPFSVerifyCalls`
- `BlueToolFixupAPFSVerifyCopyPreparations`
- `BlueToolFixupAPFSVerifyRestoredOverlaps`
- `BlueToolFixupAPFSVerifyCopySuccesses`
- `BlueToolFixupAPFSVerifyCopyFailures`
- `BlueToolFixupAPFSVerifyBluetoothDOverlaps`
- `BlueToolFixupAPFSVerifyBlueToolOverlaps`
- `BlueToolFixupAPFSVerifyBluetoothDCopySuccesses`
- `BlueToolFixupAPFSVerifyBlueToolCopySuccesses`
- `BlueToolFixupAPFSVerifyOriginalFallbacks`
- `BlueToolFixupAPFSVerifyAllocationFailures`
- `BlueToolFixupAPFSVerifyIdentityMismatches`
- `BlueToolFixupAPFSVerifyCodeSignRevalidations`
- `BlueToolFixupAPFSVerifyCodeSignRestorations`
- `BlueToolFixupAPFSVerifyCodeSignRestoreFailures`

Hook status values are defined in `APFSVerifyDiagnostics.hpp`: 0 not attempted, 1 installed, 2 disabled, 3 symbol not found, 4 unsafe existing hook, 5 unsupported short route, 6 install failure, 7 unsupported kernel (the APFS hook is gated off on this kernel by the build allow-list; page tracking may still be active).

`BlueToolFixupAPFSVerifyPageOverflows` is a live gauge: the current number of distinct unrecordable patched pages across both targets, refreshed on every page-validation callback and reset when an identity re-bind discards the records. `BlueToolFixupAPFSVerifyPageRecordUnrecorded` is the cumulative monotonic counter derived from that gauge by delta tracking (shared policy helper `accountOverflowDelta()` in `APFSVerifyPages.hpp`, covered by host tests): every distinct patched page that could never be recorded adds one and the value never decreases. A non-zero value means at least one patched page is tracked-outside capacity and therefore not protected by the workaround; because BlueToolFixup's patch set is small and stable, any increase beyond the boot-time value is worth investigating.

## Host tests

`Tests/run-host-tests.sh` builds four independent C++17 test programs with `-Wall -Wextra -Werror`, AddressSanitizer, and UndefinedBehaviorSanitizer:

- page bookkeeping, overlap bounds, per-target identity, and all-or-nothing multi-page restoration;
- bounded Boot KC Mach-O fileset symbol lookup;
- Sequoia x86_64 `VerifyArgs` size and field offsets;
- runtime orchestration, code-signature revalidation, allocation fallback, identity mismatch, private-buffer isolation, XNU file-data flags `0/2/6`, and pass-through for context-allocation, standalone context-free, and unknown flags.

## Important limitations and safety status

- The host tests validate the portable logic only. They do not emulate XNU, APFS, Lilu's live trampoline generation, VM page-in, or real code-signature revalidation.
- The Sequoia `VerifyArgs` layout is independently confirmed against the supplied macOS 15.8.3 (24H241) Boot Kernel Collection. `_VNOP_VERIFY` constructs a 0x48-byte argument record with the nine fields at offsets 0x00 through 0x40; APFS `_apfs_vnop_verify` reads the expected fields at 0x08 through 0x38. The APFS vnode-operation table maps `_vnop_verify_desc` directly to `_apfs_vnop_verify`. This is static target-binary validation, not a live runtime test. The buffer rewrite allow-list is based on the Sequoia XNU 11417.140.69 flag definitions and call sequences: flags `0` (default), `2` (`WITH_CONTEXT`), and `6` (`WITH_CONTEXT | CONTEXT_FREE`). In `decmpfs.c`, the actual uncompressed data buffer is passed with default flags (`0`); in `vfs_cluster.c`, the mapped UPL data fallback uses flags `6`. The supplied 24H241 APFS dispatch binary independently confirms the `flags` field offset at `0x38`; that binary check validates the argument layout, not the source-level semantics of every flag combination. The `vfs_cluster` fallback starts with `CONTEXT_FREE` (`4`) and ORs in `WITH_CONTEXT` (`2`) after mapping the actual file-data buffer, so flags `6` must be supported. Context-allocation (`1`), standalone context-free (`4`), and unknown flag combinations are passed through unchanged. This source branch is the matching Sequoia XNU line; it is not represented as a source snapshot of the exact 24H241 build.
- The Boot KC parser has bounds checks for Mach-O load commands, fileset entries, `__LINKEDIT`, symbol/string tables, and executable symbol addresses. Its live-memory reader assumes the kernel's mapped Boot KC address range is readable, as does the audited community implementation.
- Lilu's route chain rules are version-sensitive. Both APFS lookup paths now use `routeMultipleLong()` so Lilu receives the loaded APFS `MachInfo` and can chain medium/slotted routes. Short `E9` routes and unrecognised prologues are refused. The untouched 24H241 entry signatures are explicitly recognized (the generic route classifier alone cannot distinguish clean functions from foreign detours). Other builds require separately verified signatures. A foreign detour that coincidentally uses the same `FF 25` indirect-jump encoding as a Lilu route cannot be distinguished by opcode alone; do not combine this plug-in with another non-Lilu patcher targeting either hooked function.
- The page table is capped at 32 pages per target. Overflow is counted and does not overwrite existing records. A page that could not be recorded is not protected by this workaround.
- APFS verify-buffer allocation failure, or a verification request larger than 1 MiB, falls back to the original verifier without truncating or modifying its arguments. The corresponding allocation counter exposes allocation failures; the fallback may still encounter the original APFS hash mismatch. The 1 MiB cap is a conservative resource bound, not an asserted APFS maximum.
- Review4 and review5 passed target-Mac Release x86_64 compile/link. The supplied review5 log used `CODE_SIGNING_ALLOWED=NO`; it does not demonstrate the build script's later ad-hoc signing and signature-verification stage. Review7 adds APFS verifier result counters and a one-shot target-Mac runtime/APFS stress collector; review7 requires a fresh target-Mac build, ad-hoc signing, and signature verification before any load test. Do not install any revision into the production EFI.
- Review9 fixed the KEXT entry-wiring defect: the Xcode-generated `*_info.c` carried placeholder `kmod_info` metadata and a null `_realmain`, so the `libkmod` `__start` stub returned without ever invoking the plug-in. `Sources/kmod_info.cpp` now supplies the correct `kmod_info` and non-null `_realmain` / `_antimain` pointing at `BlueToolFixupAPFSVerifyFixup_kern_start` / `BlueToolFixupAPFSVerifyFixup_kern_stop`. This is verified statically against the rebuilt binary only; a live load test is still required.

## Mature implementation comparison

The APFS workaround follows the same core design used by [BTLEAdvFixup](https://github.com/retropineaple/ForbiddenItlwm/blob/main/BTLEAdvFixup/kern_start.cpp): preserve original page bytes, identify patched overlaps in APFS verification buffers, make a private copy, restore only the copy, and call the original APFS verifier. It does not short-circuit either code-signature validation or APFS verification.

This project is not a source-level port. It extends the tracking model to both `/usr/sbin/bluetoothd` and `/usr/sbin/BlueTool`, uses vnode address plus vnode generation for identity, and supports Sequoia's mapped-data `WITH_CONTEXT | CONTEXT_FREE` flag combination (`6`) based on the matching XNU source call path. The upstream BTLEAdvFixup APFS hook currently passes through flag combinations other than `0` and `2`; our `6` support is therefore an explicit extension and remains subject to the target-Mac runtime test. Load order remains **Lilu → BlueToolFixup → BlueToolFixupAPFSVerifyFixup**, so this hook can observe BlueToolFixup's downstream page modifications.

## Source references audited

- [BlueToolFixup 2.7.2 `BlueToolFixup.cpp`](https://github.com/acidanthera/BrcmPatchRAM/blob/2.7.2/BrcmPatchRAM/BlueToolFixup.cpp) — version-compatibility model reference: `ADDPR(config)` declares `KernelVersion::Monterey`…`KernelVersion::Tahoe`, runtime behaviour dispatches on `getKernelVersion()`/`getKernelMinorVersion()`, and a `-btlfxbeta` boot argument bypasses the range check.
- [BTLEAdvFixup `kern_start.cpp`](https://github.com/retropineaple/ForbiddenItlwm/blob/main/BTLEAdvFixup/kern_start.cpp) — per-version ABI dispatch reference: its `VerifyArgs` struct branches on `BTLEADV_SONOMA`/`BTLEADV_SEQUOIA`/Tahoe macros (`verifyKind` exists only from macOS 26), and its page hook follows BlueToolFixup's.
- [XNU 11417.140.69 `vnode_if.h`](https://github.com/apple-oss-distributions/xnu/blob/xnu-11417.140.69/bsd/sys/vnode_if.h) — Sequoia `vnode_verify_flags_t` definitions and argument contract.
- [XNU 11417.140.69 `vfs_cluster.c`](https://github.com/apple-oss-distributions/xnu/blob/xnu-11417.140.69/bsd/vfs/vfs_cluster.c) — mapped-buffer fallback combines `CONTEXT_FREE` and `WITH_CONTEXT`.
- [XNU 11417.140.69 `decmpfs.c`](https://github.com/apple-oss-distributions/xnu/blob/xnu-11417.140.69/bsd/kern/decmpfs.c) — uncompressed data is verified using a non-null buffer and default flags (`0`).
- [XNU 11417.140.69 `kpi_vfs.c`](https://github.com/apple-oss-distributions/xnu/blob/xnu-11417.140.69/bsd/vfs/kpi_vfs.c) — `VNOP_VERIFY` default-context selection and dispatch.
- [Pinned Lilu `kern_patcher.cpp`](https://github.com/acidanthera/Lilu/blob/05001c3997eb2d7f342ebf006068702732710e37/Lilu/Sources/kern_patcher.cpp)
- [Pinned Lilu `kern_patcher.hpp`](https://github.com/acidanthera/Lilu/blob/05001c3997eb2d7f342ebf006068702732710e37/Lilu/Headers/kern_patcher.hpp)
- [BTLEAdvFixup APFS implementation](https://github.com/retropineaple/ForbiddenItlwm/blob/main/BTLEAdvFixup/kern_start.cpp)
- [BTLEAdvFixup Boot KC symbol parser](https://github.com/retropineaple/ForbiddenItlwm/blob/main/BTLEAdvFixup/BTLEAdvKcSymbol.hpp)
- [ForbiddenItlwm issue #62](https://github.com/retropineaple/ForbiddenItlwm/issues/62)

## OpenCore integration (after a successful local build)

Add the built `BlueToolFixupAPFSVerifyFixup.kext` under `EFI/OC/Kexts` and add it to `Kernel -> Add`. Use the bundle's actual executable and plist paths:

- `BundlePath`: `BlueToolFixupAPFSVerifyFixup.kext`
- `ExecutablePath`: `Contents/MacOS/BlueToolFixupAPFSVerifyFixup`
- `PlistPath`: `Contents/Info.plist`
- `Arch`: `x86_64`
- `MinKernel`: `21.0.0` (Monterey; matches BlueToolFixup's declared range — the APFS hook's own build gate still restricts it to verified Sequoia builds)
- `MaxKernel`: `25.99.99` (Tahoe)
- `Enabled`: `true`

Keep the order in `Kernel -> Add` as **Lilu → BlueToolFixup → BlueToolFixupAPFSVerifyFixup**. Do not add BTLEAdvFixup; this plug-in does not need its Intel-specific functionality. Keep a bootable OpenCore USB backup and a way to disable the new entry before the first test boot.

After boot, inspect the published status and counters:

```sh
ioreg -l -w0 | grep -E '"BlueToolFixupAPFSVerify(CodeSignHook|APFSHook|BluetoothDPages|BlueToolPages|PageOverflows|PageRecordUnrecorded|Calls|CopyPreparations|RestoredOverlaps|AllocationFailures|IdentityMismatches|CodeSignRevalidations|CodeSignRestorations|CodeSignRestoreFailures)"'
```

Both `BlueToolFixupAPFSVerifyCodeSignHook` and `BlueToolFixupAPFSVerifyAPFSHook` must be `1` for the complete workaround to be active. A value other than `1` means the corresponding hook was not installed; do not treat the presence of the KEXT in `kmutil showloaded` as proof that the APFS workaround is active.

## One-shot macOS runtime/APFS test

After installing the test KEXT through a recoverable OpenCore EFI and booting macOS 15.8.3 (24H241), run:

```sh
./Scripts/validate-macos-runtime.sh --stress-warn
```

The script checks the exact supported OS/architecture, confirms both hooks are active, verifies the on-disk signatures of `bluetoothd` and `BlueTool`, performs a bounded WARN-level memory-pressure exercise while rereading both targets, and captures before/after IORegistry counters plus relevant kernel logs to the Desktop. Save open work first; the stress phase deliberately allocates memory until macOS reports WARN pressure and can temporarily slow the machine. It does not request CRITICAL pressure. Press Control-C to stop the exercise.

A conclusive APFS-path pass requires all of the following: `BlueToolFixupAPFSVerifyCopyPreparations`, `BlueToolFixupAPFSVerifyRestoredOverlaps`, and the per-target `BlueToolFixupAPFSVerifyBluetoothDCopySuccesses` and `BlueToolFixupAPFSVerifyBlueToolCopySuccesses` each increase during the exercise; `BlueToolFixupAPFSVerifyCopyFailures` does not increase; both hook statuses remain `1`; and the two target executable signature checks pass. If the counters do not increase, the result is **inconclusive**, not a pass: the test did not demonstrate that a compressed verification block overlapping a tracked patched page was reverified. `BlueToolFixupAPFSVerifyOriginalFallbacks` is expected to increase because unrelated requests and unsupported call forms must continue through the original verifier.

This test is intentionally limited to the target build and must first be performed with a bootable recovery path. Do not use the production EFI as the first test environment.


## Current validation boundary

The Release build script compiles the x86_64 KEXT, applies an ad-hoc signature, and verifies that signature. Review4 and review5 compile/link succeeded on the target Mac; review5's supplied direct Xcode log did not run the script's ad-hoc signing stage. Review7's diagnostic instrumentation and runtime collector require a fresh target-Mac build and signing check. Passing a build does not establish that the APFS hook is safe to load. The exact macOS 15.8.3 (24H241) `_apfs_vnop_verify` ABI and APFS vnode-operation binding have now been checked against the target binary; initial runtime testing must still use a recoverable OpenCore USB rather than the production EFI. Unknown or unrecognized existing hook prologues are rejected rather than chained.


### KEXT load metadata

The IOKit personality declares `IOMatchCategory` (not `IOClassCategory`) and the bundle declares `OSBundleRequired = Root`, matching the boot-time Lilu plug-in metadata convention. Host tests validate these plist fields.
