#!/usr/bin/env python3
import plistlib
import sys

with open(sys.argv[1], "rb") as stream:
    plist = plistlib.load(stream)

bundle_id = "com.github.zjr-attention.BlueToolFixupAPFSVerifyFixup"
personality = plist["IOKitPersonalities"][bundle_id]
assert personality["IOProviderClass"] == "IOResources"
assert personality["IOResourceMatch"] == "IOKit"
assert personality["IOMatchCategory"] == "$(PRODUCT_NAME)"
assert "IOClassCategory" not in personality
assert plist["OSBundleRequired"] == "Root"
assert plist["CFBundleIdentifier"] == "$(PRODUCT_BUNDLE_IDENTIFIER)"
assert plist["OSBundleLibraries"]["as.vit9696.Lilu"] == "1.7.3"
assert "com.bluetoolfixup.apfsverifyfixup" not in plist["IOKitPersonalities"]

# 声明范围为 Sonoma(23)→Tahoe(25)。
with open(sys.argv[2], "r", encoding="utf-8") as source:
    text = source.read()
assert "KernelVersion::Sonoma," in text, "minKernel must remain KernelVersion::Sonoma"
assert "KernelVersion::Tahoe," in text, "maxKernel must remain KernelVersion::Tahoe"
assert "KernelVersion::Monterey," not in text, "unsupported Monterey declaration leaked back in"
assert "-apfsverifybeta" in text, "beta boot-arg parity with BlueToolFixup -btlfxbeta is required"
assert "APFSVerifyWatchdog.hpp" in text, "kernel watchdog policy must stay wired into the kext"
assert "kauth_listen_scope" in text, "bluetoothd must be tracked without a userland helper"
assert '"_proc_task"' in text and '"_get_task_phys_footprint"' in text and '"_psignal"' in text, \
    "private watchdog symbols must be resolved dynamically"
assert "OSDynamicCast(OSNumber" in text and '"ConnectionHandle"' in text, \
    "kernel watchdog must enumerate active IOBluetoothDevice nodes"
assert "SIGKILL" in text, "launchd must own bluetoothd respawn after the watchdog signal"
assert "launchctl" not in text and "system_profiler" not in text, \
    "kernel watchdog must not invoke userland tools"
exec_callback = text[text.index("static int watchdogExecCallback"):
                     text.index("static WatchdogProcessSample sampleWatchdogProcess")]
assert "proc_selfpid" in exec_callback and "__atomic_compare_exchange_n" in exec_callback
for forbidden in ("proc_find", "proc_task", "task_reference", "IOLock",
                  "requestPublish", "gWatchdogProcTask"):
    assert forbidden not in exec_callback, \
        f"exec callback must stay non-blocking and defer {forbidden} to the watchdog thread"

# 大版本支持:入口分类不再依赖具体构建号或逐构建 prologue 表。
assert "classifySupportedEntry(" in text, "kern_start.cpp must use the runtime entry classifier"
assert "readKernelBuildNumber" not in text, "build-number gating must not restrict supported point releases"

with open(sys.argv[2].rsplit("/", 1)[0] + "/../APFSVerifyCompat.hpp", "r", encoding="utf-8") as stream:
    compat = stream.read()
assert "APFSVerifyBuildTable.hpp" not in compat, "compat must not depend on a per-build table"
assert "isVerifiedSequoiaBuild" not in compat, "compat must not gate on a per-build allow-list"
assert "apfsVerifyAllowedOnKernel(uint32_t major)" in compat, "APFS hook must be gated by kernel major"
assert "CompatSonoma = 23" in compat and "CompatTahoe = 25" in compat, "compat must cover Sonoma→Tahoe"
assert "patchedAPFSVerifyBase" in text and "patchedAPFSVerifyTahoe" in text, "kern_start must dispatch 72/80-byte ABI"

with open(sys.argv[3], "r", encoding="utf-8") as stream:
    kmod = stream.read()
assert f"KMOD_EXPLICIT_DECL({bundle_id}," in kmod, "kmod_info name must match CFBundleIdentifier"
assert "com.bluetoolfixup.apfsverifyfixup" not in kmod, "stale bundle identifier in kmod_info"

with open(sys.argv[4], "r", encoding="utf-8") as stream:
    project = stream.read()
assert project.count(f"PRODUCT_BUNDLE_IDENTIFIER = {bundle_id};") == 2
assert "PRODUCT_BUNDLE_IDENTIFIER = com.bluetoolfixup.apfsverifyfixup;" not in project
print("BlueToolFixupAPFSVerifyFixup KEXT metadata: all tests passed")
