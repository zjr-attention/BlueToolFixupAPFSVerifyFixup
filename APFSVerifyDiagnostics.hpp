// BlueToolFixupAPFSVerifyFixup: lock-protected diagnostic counters and hook status.
// The kernel adapter updates these counters atomically; hook status uses atomic load/store.
#pragma once
#include <stdint.h>

namespace APFSVerify {

enum class HookStatus : uint32_t {
    NotAttempted = 0,
    Installed = 1,
    DisabledByBootArg = 2,
    SymbolNotFound = 3,
    UnsafeExistingHook = 4,
    UnsupportedShortJump = 5,
    InstallFailed = 6,
    // 当前内核不在 APFS hook 的支持矩阵内(例如 Monterey→Sonoma,
    // 或 Sequoia 上尚未收录入口签名的构建)。插件本身仍可加载。
    UnsupportedKernel = 7
};

struct Diagnostics {
    HookStatus apfsVerifyHook{HookStatus::NotAttempted};
    HookStatus codeSignHook{HookStatus::NotAttempted};
    uint64_t trackedBluetoothDPages{};
    uint64_t trackedBlueToolPages{};
    uint64_t pageRecordOverflows{};
    // Cumulative count of distinct patched pages that could not be recorded
    // (a target table was full). Unlike pageRecordOverflows, which is a live
    // gauge refreshed on every page-validation callback, this never decreases.
    uint64_t pageRecordUnrecorded{};
    uint64_t apfsVerifyCalls{};
    uint64_t apfsVerifyCopyPreparations{};
    uint64_t apfsVerifyRestoredPageOverlaps{};
    uint64_t apfsVerifyCopySuccesses{};
    uint64_t apfsVerifyCopyFailures{};
    uint64_t bluetoothDVerifyOverlaps{};
    uint64_t blueToolVerifyOverlaps{};
    uint64_t bluetoothDVerifyCopySuccesses{};
    uint64_t blueToolVerifyCopySuccesses{};
    uint64_t apfsVerifyOriginalFallbacks{};
    uint64_t apfsVerifyAllocationFailures{};
    uint64_t apfsVerifyIdentityMismatches{};
    uint64_t codeSignRevalidations{};
    uint64_t codeSignRestorations{};
    uint64_t codeSignRestoreFailures{};
};

inline void incrementSaturated(uint64_t &value, uint64_t amount = 1) {
    constexpr uint64_t max = UINT64_MAX;
    value = amount > max - value ? max : value + amount;
}

inline void incrementSaturatedAtomic(uint64_t &value, uint64_t amount = 1) {
    uint64_t observed = __atomic_load_n(&value, __ATOMIC_RELAXED);
    for (;;) {
        const uint64_t desired = amount > UINT64_MAX - observed ? UINT64_MAX : observed + amount;
        if (__atomic_compare_exchange_n(&value, &observed, desired, false,
                                        __ATOMIC_RELAXED, __ATOMIC_RELAXED))
            return;
    }
}

} // namespace APFSVerify
