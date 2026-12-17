#include "kern_start.hpp"

#include "../APFSVerifyCompat.hpp"

#include <IOKit/IORegistryEntry.h>
#include <sys/param.h>
#include <sys/vnode.h>
#include <mach/mach_types.h>
#include <kern/thread_call.h>
#include <string.h>
#include <sys/errno.h>

using namespace APFSVerify;

namespace {

// XNU 全局构建字符串(例如 "24H241"),由内核链接器脚本提供。
// 不能直接 #include <libkern/version.h>:该头在 extern "C" 内声明
// version_major/version_minor,会与 Lilu kern_util.hpp 中已在 C++
// linkage 下声明的同名符号冲突(language linkage mismatch)。
// 这里只声明本文件需要的 osversion,与内核导出符号一致。
extern "C" const char osversion[];

// 读取内核构建号(osversion[] 尾部数字,例如 "24H241" → 241),
// 用于 APFS hook 的构建白名单校验。与 Lilu 的 getKernelVersion()
// 一样基于编译期内核常量,不经过 sysctl,因此无运行时失败路径;
// 解析失败返回 0,调用方按 fail-closed 处理(0 不在白名单内)。
static uint32_t readKernelBuildNumber() {
    // 形如 "24H241":找到 'H' 后解析其后的构建号。
    const char *h = strchr(osversion, 'H');
    if (!h || h[1] == '\0')
        return 0;
    uint32_t build = 0;
    for (const char *p = h + 1; *p >= '0' && *p <= '9'; ++p)
        build = build * 10 + static_cast<uint32_t>(*p - '0');
    return build;
}

static IOLock *gStateLock {};
static State gState {};
static uint8_t *gPageScratch {};
static thread_call_t gPublishCall {};
static Diagnostics gDiagnostics {};
static mach_vm_address_t gOriginalCSValidate {};
static mach_vm_address_t gOriginalAPFSVerify {};
static mach_vm_address_t gEarlyAPFSVerify {};
// Written on the Lilu callback path, read from the kext-load callback and the
// deferred-install path. Both run on Lilu's kernel threads; the accesses are
// made explicit atomics so the hook-installation handshake (codesign hook
// installed -> APFS load pending -> install once) is race-free by contract
// rather than by convention.
static bool gKeepSymbols {}; // set once during initializeRuntime, before hooks install
static bool gCodeSignHookInstalled {};
static bool gAPFSLoadPending {};
static bool gAPFSHookAttempted {};
static mach_vm_address_t gAPFSLoadedAddress {};
static size_t gAPFSLoadedSize {};

inline bool loadFlagAtomic(const bool &flag) {
    return __atomic_load_n(&flag, __ATOMIC_ACQUIRE);
}
inline void storeFlagAtomic(bool &flag, bool value) {
    __atomic_store_n(&flag, value, __ATOMIC_RELEASE);
}
inline mach_vm_address_t loadAddressAtomic(const mach_vm_address_t &address) {
    return __atomic_load_n(&address, __ATOMIC_ACQUIRE);
}
inline size_t loadSizeAtomic(const size_t &size) {
    return __atomic_load_n(&size, __ATOMIC_ACQUIRE);
}

static const char *gAPFSPaths[] {
    "/System/Library/Extensions/apfs.kext/Contents/MacOS/apfs"
};
static KernelPatcher::KextInfo gAPFSInfo {
    "com.apple.filesystems.apfs", gAPFSPaths, 1, {true}, {}, KernelPatcher::KextInfo::Unloaded
};

static void lockState(void *) { IOLockLock(gStateLock); }
static void unlockState(void *) { IOLockUnlock(gStateLock); }
static uint8_t *allocateVerifyCopy(void *, size_t size) {
    return static_cast<uint8_t *>(IOMalloc(size));
}
static void freeVerifyCopy(void *, uint8_t *buffer, size_t size) {
    IOFree(buffer, size);
}
static RuntimeOps runtimeOps() {
    return {nullptr, lockState, unlockState, allocateVerifyCopy, freeVerifyCopy};
}
static void setHookStatus(HookStatus &slot, HookStatus value) {
    // The *_n atomic builtins only accept integer and pointer scalar types.
    // HookStatus is an enum; use the generic builtin to preserve its exact type.
    __atomic_store(&slot, &value, __ATOMIC_RELAXED);
}

static HookStatus loadHookStatus(HookStatus &slot) {
    HookStatus value;
    __atomic_load(&slot, &value, __ATOMIC_RELAXED);
    return value;
}

static PageRecord *allocatePageRecord(void *) {
    return static_cast<PageRecord *>(IOMalloc(sizeof(PageRecord)));
}
static void freePageRecord(void *, PageRecord *record) {
    IOFree(record, sizeof(PageRecord));
}

// Cumulative "distinct patched pages that could never be recorded" accounting.
// The per-target overflow gauge is refreshed from gState on every publish, so
// the cumulative counter is derived by delta tracking. The policy helper lives
// in APFSVerifyPages.hpp so the host tests exercise the exact same logic.
static UnrecordedAccounting gUnrecordedAccounting {};

static Target targetForPath(vnode_t vp, bool &found) {
    found = false;
    char path[PATH_MAX] {};
    int pathLength = sizeof(path);
    if (!vp || vn_getpath(vp, path, &pathLength) != 0)
        return Target::BluetoothD;
    if (strcmp(path, "/usr/sbin/bluetoothd") == 0) {
        found = true;
        return Target::BluetoothD;
    }
    if (strcmp(path, "/usr/sbin/BlueTool") == 0) {
        found = true;
        return Target::BlueTool;
    }
    return Target::BluetoothD;
}

static void requestPublish() {
    if (gPublishCall)
        thread_call_enter(gPublishCall);
}

static void publishDiagnostics(thread_call_param_t, thread_call_param_t) {
    IORegistryEntry *root = IORegistryEntry::getRegistryRoot();
    if (!root)
        return;
    root->setProperty("BlueToolFixupAPFSVerifyCodeSignHook", static_cast<uint32_t>(loadHookStatus(gDiagnostics.codeSignHook)), 32);
    root->setProperty("BlueToolFixupAPFSVerifyAPFSHook", static_cast<uint32_t>(loadHookStatus(gDiagnostics.apfsVerifyHook)), 32);
    root->setProperty("BlueToolFixupAPFSVerifyBluetoothDPages", __atomic_load_n(&gDiagnostics.trackedBluetoothDPages, __ATOMIC_RELAXED), 64);
    root->setProperty("BlueToolFixupAPFSVerifyBlueToolPages", __atomic_load_n(&gDiagnostics.trackedBlueToolPages, __ATOMIC_RELAXED), 64);
    root->setProperty("BlueToolFixupAPFSVerifyPageOverflows", __atomic_load_n(&gDiagnostics.pageRecordOverflows, __ATOMIC_RELAXED), 64);
    root->setProperty("BlueToolFixupAPFSVerifyPageRecordUnrecorded", __atomic_load_n(&gDiagnostics.pageRecordUnrecorded, __ATOMIC_RELAXED), 64);
    root->setProperty("BlueToolFixupAPFSVerifyCalls", __atomic_load_n(&gDiagnostics.apfsVerifyCalls, __ATOMIC_RELAXED), 64);
    root->setProperty("BlueToolFixupAPFSVerifyCopyPreparations", __atomic_load_n(&gDiagnostics.apfsVerifyCopyPreparations, __ATOMIC_RELAXED), 64);
    root->setProperty("BlueToolFixupAPFSVerifyRestoredOverlaps", __atomic_load_n(&gDiagnostics.apfsVerifyRestoredPageOverlaps, __ATOMIC_RELAXED), 64);
    root->setProperty("BlueToolFixupAPFSVerifyCopySuccesses", __atomic_load_n(&gDiagnostics.apfsVerifyCopySuccesses, __ATOMIC_RELAXED), 64);
    root->setProperty("BlueToolFixupAPFSVerifyCopyFailures", __atomic_load_n(&gDiagnostics.apfsVerifyCopyFailures, __ATOMIC_RELAXED), 64);
    root->setProperty("BlueToolFixupAPFSVerifyBluetoothDOverlaps", __atomic_load_n(&gDiagnostics.bluetoothDVerifyOverlaps, __ATOMIC_RELAXED), 64);
    root->setProperty("BlueToolFixupAPFSVerifyBlueToolOverlaps", __atomic_load_n(&gDiagnostics.blueToolVerifyOverlaps, __ATOMIC_RELAXED), 64);
    root->setProperty("BlueToolFixupAPFSVerifyBluetoothDCopySuccesses", __atomic_load_n(&gDiagnostics.bluetoothDVerifyCopySuccesses, __ATOMIC_RELAXED), 64);
    root->setProperty("BlueToolFixupAPFSVerifyBlueToolCopySuccesses", __atomic_load_n(&gDiagnostics.blueToolVerifyCopySuccesses, __ATOMIC_RELAXED), 64);
    root->setProperty("BlueToolFixupAPFSVerifyOriginalFallbacks", __atomic_load_n(&gDiagnostics.apfsVerifyOriginalFallbacks, __ATOMIC_RELAXED), 64);
    root->setProperty("BlueToolFixupAPFSVerifyAllocationFailures", __atomic_load_n(&gDiagnostics.apfsVerifyAllocationFailures, __ATOMIC_RELAXED), 64);
    root->setProperty("BlueToolFixupAPFSVerifyIdentityMismatches", __atomic_load_n(&gDiagnostics.apfsVerifyIdentityMismatches, __ATOMIC_RELAXED), 64);
    root->setProperty("BlueToolFixupAPFSVerifyCodeSignRevalidations", __atomic_load_n(&gDiagnostics.codeSignRevalidations, __ATOMIC_RELAXED), 64);
    root->setProperty("BlueToolFixupAPFSVerifyCodeSignRestorations", __atomic_load_n(&gDiagnostics.codeSignRestorations, __ATOMIC_RELAXED), 64);
    root->setProperty("BlueToolFixupAPFSVerifyCodeSignRestoreFailures", __atomic_load_n(&gDiagnostics.codeSignRestoreFailures, __ATOMIC_RELAXED), 64);
}

static void updatePageCounters() {
    IOLockLock(gStateLock);
    const uint64_t currentGauge =
        static_cast<uint64_t>(gState.targets[0].pages.overflowCount) +
        static_cast<uint64_t>(gState.targets[1].pages.overflowCount);
    // Overflow counts are monotonic between identity re-binds; the delta since
    // the previous publish accumulates every distinct unrecordable patched page
    // without ever under-counting or re-counting an already-reported overflow.
    accountOverflowDelta(gUnrecordedAccounting, currentGauge);
    __atomic_store_n(&gDiagnostics.trackedBluetoothDPages,
        static_cast<uint64_t>(gState.targets[targetIndex(Target::BluetoothD)].pages.count), __ATOMIC_RELAXED);
    __atomic_store_n(&gDiagnostics.trackedBlueToolPages,
        static_cast<uint64_t>(gState.targets[targetIndex(Target::BlueTool)].pages.count), __ATOMIC_RELAXED);
    __atomic_store_n(&gDiagnostics.pageRecordOverflows,
        currentGauge, __ATOMIC_RELAXED);
    __atomic_store_n(&gDiagnostics.pageRecordUnrecorded, gUnrecordedAccounting.cumulative, __ATOMIC_RELAXED);
    IOLockUnlock(gStateLock);
}

static void patchedCSValidatePage(vnode_t vp, memory_object_t pager,
                                  memory_object_offset_t pageOffset, const void *data,
                                  int *validated, int *tainted, int *nx) {
    if (!gOriginalCSValidate) return;
    bool matched = false;
    const Target target = targetForPath(vp, matched);
    if (!matched || !data || !gStateLock || !gPageScratch) {
        FunctionCast(patchedCSValidatePage, gOriginalCSValidate)(
            vp, pager, pageOffset, data, validated, tainted, nx);
        return;
    }

    TargetState *targetState = stateFor(gState, target);
    const uintptr_t vnodeToken = reinterpret_cast<uintptr_t>(vp);
    const uint32_t vnodeGeneration = vnode_vid(vp);
    const RuntimeOps ops = runtimeOps();
    PageCaptureResult capture = runPageValidation(*targetState, ops,
        vnodeToken, vnodeGeneration, pageOffset,
        const_cast<uint8_t *>(static_cast<const uint8_t *>(data)), PAGE_SIZE,
        gPageScratch, PAGE_SIZE, [&]() {
            FunctionCast(patchedCSValidatePage, gOriginalCSValidate)(
                vp, pager, pageOffset, data, validated, tainted, nx);
        });

    if (capture.restoredForCodeSignature) {
        incrementSaturatedAtomic(gDiagnostics.codeSignRestorations);
        incrementSaturatedAtomic(gDiagnostics.codeSignRevalidations);
    }
    if (capture.status == PageCaptureStatus::UnexpectedPageContents)
        incrementSaturatedAtomic(gDiagnostics.codeSignRestoreFailures);
    updatePageCounters();
    requestPublish();
}

static int patchedAPFSVerify(SequoiaVerifyArgs *args) {
    if (!gOriginalAPFSVerify)
        return EINVAL;
    const uintptr_t token = args && args->vp ? reinterpret_cast<uintptr_t>(args->vp) : 0;
    const uint32_t generation = args && args->vp ? vnode_vid(static_cast<vnode_t>(args->vp)) : 0;
    const RuntimeOps ops = runtimeOps();
    // 按运行内核的 XNU 行选择文件数据 flags 白名单(参照 BTLEAdvFixup
    // 的按版本分发方式):Sequoia 及更新放行 mapped-data 的 6;
    // 更早内核只放行 0/2,其余组合透传给原始 verifier。
    const bool flagsSupported = supportsFileDataVerificationFlagsForKernel(
        args ? args->flags : -1, static_cast<uint32_t>(getKernelVersion()));
    const int result = runApfsVerify(gState, ops, token, generation, args,
        &gDiagnostics, flagsSupported,
        [&](SequoiaVerifyArgs *verifyArgs) {
            return FunctionCast(patchedAPFSVerify, gOriginalAPFSVerify)(verifyArgs);
        });
    requestPublish();
    return result;
}

static const uint8_t *readRunningKC(void *, uint64_t address, uint64_t) {
    return reinterpret_cast<const uint8_t *>(address);
}

static void findEarlyAPFSVerify() {
    gEarlyAPFSVerify = 0;
    MachInfo *kernel = MachInfo::create();
    if (!kernel) {
        SYSLOG(MODULE_SHORT, "cannot allocate MachInfo for Boot KC lookup");
        return;
    }
    const mach_vm_address_t kernelBase = kernel->findKernelBase();
    MachInfo::deleter(kernel);
    uint64_t symbol = 0;
    if (kernelBase && findKCSymbol(nullptr, readRunningKC, kernelBase,
            "com.apple.filesystems.apfs", "_apfs_vnop_verify", symbol) == KCSymbolResult::Found) {
        gEarlyAPFSVerify = symbol;
        SYSLOG(MODULE_SHORT, "resolved _apfs_vnop_verify from Boot KC at %llx", symbol);
    } else {
        SYSLOG(MODULE_SHORT, "Boot KC lookup did not resolve _apfs_vnop_verify");
    }
}

static void installAPFSVerifyHook(KernelPatcher &patcher, size_t index,
                                  mach_vm_address_t address, size_t size);

static void patcherLoaded(void *, KernelPatcher &patcher) {
    // The Boot KC symbol table can be jettisoned shortly after this callback.
    findEarlyAPFSVerify();

    const mach_vm_address_t csAddress = patcher.solveSymbol(KernelPatcher::KernelID, "_cs_validate_page");
    patcher.clearError();
    if (!csAddress) {
        setHookStatus(gDiagnostics.codeSignHook, HookStatus::SymbolNotFound);
        SYSLOG(MODULE_SHORT, "_cs_validate_page not found; APFS workaround disabled");
        requestPublish();
        return;
    }

    const ExistingRoute route = classifySupportedEntry(
        reinterpret_cast<const uint8_t *>(csAddress), 17,
        SupportedEntry::CSValidatePage24H241);
    if (!isRouteChainable(route)) {
        const HookStatus status = route == ExistingRoute::Short
            ? HookStatus::UnsupportedShortJump : HookStatus::UnsafeExistingHook;
        setHookStatus(gDiagnostics.codeSignHook, status);
        SYSLOG(MODULE_SHORT,
            "_cs_validate_page entry is not a recognized clean/Lilu route; refusing chain (route=%u); "
            "with BlueToolFixup loaded it must precede this plug-in in Kernel -> Add",
            static_cast<unsigned>(route));
        requestPublish();
        return;
    }

    KernelPatcher::RouteRequest request("_cs_validate_page", patchedCSValidatePage, gOriginalCSValidate);
    if (patcher.routeMultipleLong(KernelPatcher::KernelID, &request, 1)) {
        storeFlagAtomic(gCodeSignHookInstalled, true);
        setHookStatus(gDiagnostics.codeSignHook, HookStatus::Installed);
        SYSLOG(MODULE_SHORT, "_cs_validate_page hook installed");
    } else {
        setHookStatus(gDiagnostics.codeSignHook, HookStatus::InstallFailed);
        __atomic_store_n(&gOriginalCSValidate, 0, __ATOMIC_RELEASE);
        patcher.clearError();
        SYSLOG(MODULE_SHORT, "_cs_validate_page hook installation failed");
    }
    if (loadFlagAtomic(gCodeSignHookInstalled) && loadFlagAtomic(gAPFSLoadPending)) {
        storeFlagAtomic(gAPFSLoadPending, false);
        installAPFSVerifyHook(patcher, gAPFSInfo.loadIndex,
                              loadAddressAtomic(gAPFSLoadedAddress), loadSizeAtomic(gAPFSLoadedSize));
    }
    requestPublish();
}

static void installAPFSVerifyHook(KernelPatcher &patcher, size_t index,
                                  mach_vm_address_t address, size_t size) {
    if (__atomic_exchange_n(&gAPFSHookAttempted, true, __ATOMIC_ACQ_REL) ||
        index != gAPFSInfo.loadIndex || !loadFlagAtomic(gCodeSignHookInstalled))
        return;

    // 版本兼容策略(参照 BlueToolFixup):插件声明范围已放宽到
    // Monterey→Tahoe,但 APFS hook 依赖 Darwin 24 校验过的
    // SequoiaVerifyArgs 布局与已收录的入口签名。非白名单构建上
    // 显式禁用 APFS hook 并发布 UnsupportedKernel,页面跟踪仍然可用。
    const uint32_t kernelMajor = static_cast<uint32_t>(getKernelVersion());
    const uint32_t kernelBuild = readKernelBuildNumber();
    if (!apfsVerifyAllowedOnKernel(kernelMajor, kernelBuild)) {
        setHookStatus(gDiagnostics.apfsVerifyHook, HookStatus::UnsupportedKernel);
        SYSLOG(MODULE_SHORT,
            "APFS verify hook unsupported on kernel %u build %u; page tracking only",
            kernelMajor, kernelBuild);
        requestPublish();
        return;
    }

    // A zero-sized or missing APFS image range cannot validate an early Boot KC
    // address. Fail closed rather than accepting an unbounded address.
    if (!address || !size) {
        setHookStatus(gDiagnostics.apfsVerifyHook, HookStatus::UnsafeExistingHook);
        SYSLOG(MODULE_SHORT, "APFS image range is invalid; refusing verify hook");
        requestPublish();
        return;
    }

    mach_vm_address_t early = gEarlyAPFSVerify;
    if (early && !containsImageRange(address, size, early, 17))
        early = 0;

    mach_vm_address_t byName = 0;
    if (gKeepSymbols) {
        byName = patcher.solveSymbol(index, "_apfs_vnop_verify", address, size);
        patcher.clearError();
        if (byName && !containsImageRange(address, size, byName, 17))
            byName = 0;
    }

    bool installed = false;
    if (byName) {
        const ExistingRoute route = classifySupportedEntry(
            reinterpret_cast<const uint8_t *>(byName), 17,
            SupportedEntry::APFSVerify24H241);
        if (isRouteChainable(route)) {
            KernelPatcher::RouteRequest request("_apfs_vnop_verify", patchedAPFSVerify, gOriginalAPFSVerify);
            patcher.clearError();
            installed = patcher.routeMultipleLong(index, &request, 1, address, size);
            if (!installed) {
                gOriginalAPFSVerify = 0;
                patcher.clearError();
            }
        }
    } else if (early) {
        const ExistingRoute route = classifySupportedEntry(
            reinterpret_cast<const uint8_t *>(early), 17,
            SupportedEntry::APFSVerify24H241);
        if (isRouteChainable(route)) {
            // RouteRequest with a null symbol preserves the pre-resolved address.
            // routeMultipleLong supplies the APFS MachInfo to Lilu's chain logic,
            // including its address-slot handling for an existing medium route.
            KernelPatcher::RouteRequest request(
                nullptr, patchedAPFSVerify, gOriginalAPFSVerify);
            request.from = early;
            patcher.clearError();
            installed = patcher.routeMultipleLong(index, &request, 1, address, size);
            if (!installed) {
                gOriginalAPFSVerify = 0;
                patcher.clearError();
            }
        }
    }

    if (installed)
        setHookStatus(gDiagnostics.apfsVerifyHook, HookStatus::Installed);
    else if (!byName && !early)
        setHookStatus(gDiagnostics.apfsVerifyHook, HookStatus::SymbolNotFound);
    else if ((byName && classifySupportedEntry(reinterpret_cast<const uint8_t *>(byName), 17,
                                                   SupportedEntry::APFSVerify24H241) == ExistingRoute::Short) ||
             (early && classifySupportedEntry(reinterpret_cast<const uint8_t *>(early), 17,
                                                   SupportedEntry::APFSVerify24H241) == ExistingRoute::Short))
        setHookStatus(gDiagnostics.apfsVerifyHook, HookStatus::UnsupportedShortJump);
    else
        setHookStatus(gDiagnostics.apfsVerifyHook, HookStatus::UnsafeExistingHook);
    SYSLOG(MODULE_SHORT, "APFS verify hook %s", installed ? "installed" : "not installed safely");
    requestPublish();
}

static void apfsLoaded(void *, KernelPatcher &patcher, size_t index,
                       mach_vm_address_t address, size_t size) {
    if (index != gAPFSInfo.loadIndex)
        return;
    __atomic_store_n(&gAPFSLoadedAddress, address, __ATOMIC_RELEASE);
    __atomic_store_n(&gAPFSLoadedSize, size, __ATOMIC_RELEASE);
    if (!loadFlagAtomic(gCodeSignHookInstalled)) {
        storeFlagAtomic(gAPFSLoadPending, true);
        return;
    }
    installAPFSVerifyHook(patcher, index, address, size);
}

static void destroyRuntime() {
    for (size_t i = 0; i < 2; ++i)
        destroyPageTable(gState.targets[i].pages);
    if (gPublishCall) {
        thread_call_free(gPublishCall);
        gPublishCall = nullptr;
    }
    if (gPageScratch) {
        IOFree(gPageScratch, PAGE_SIZE);
        gPageScratch = nullptr;
    }
    if (gStateLock) {
        IOLockFree(gStateLock);
        gStateLock = nullptr;
    }
}

static bool initializeRuntime() {
    gStateLock = IOLockAlloc();
    gPageScratch = static_cast<uint8_t *>(IOMalloc(PAGE_SIZE));
    gPublishCall = thread_call_allocate(publishDiagnostics, nullptr);
    if (!gStateLock || !gPageScratch || !gPublishCall) {
        destroyRuntime();
        return false;
    }
    memset(gPageScratch, 0, PAGE_SIZE);

    for (size_t i = 0; i < 2; ++i) {
        if (!initializePageTable(gState.targets[i].pages, allocatePageRecord,
                                 freePageRecord, nullptr)) {
            destroyRuntime();
            return false;
        }
    }
    int keep = 0;
    gKeepSymbols = PE_parse_boot_argn("keepsyms", &keep, sizeof(keep)) && keep;
    return true;
}

} // namespace

void apfsVerifyFixupStart() {
    if (!initializeRuntime()) {
        SYSLOG(MODULE_SHORT, "initialization failed; refusing to install hooks");
        setHookStatus(gDiagnostics.codeSignHook, HookStatus::InstallFailed);
        setHookStatus(gDiagnostics.apfsVerifyHook, HookStatus::InstallFailed);
        requestPublish();
        return;
    }

    lilu.onPatcherLoadForce(patcherLoaded);
    lilu.onKextLoadForce(&gAPFSInfo, 1, apfsLoaded);
}

static const char *bootargOff[] {"-apfsverifyoff"};
// 与 BlueToolFixup 的 -btlfxbeta 相同的 beta 放行机制:
// beta 系统上越过 minKernel/maxKernel 范围检查强制启用。
static const char *bootargBeta[] {"-apfsverifybeta"};

PluginConfiguration ADDPR(config) {
    xStringify(PRODUCT_NAME),
    parseModuleVersion(xStringify(MODULE_VERSION)),
    LiluAPI::AllowNormal | LiluAPI::AllowInstallerRecovery | LiluAPI::AllowSafeMode,
    bootargOff, arrsize(bootargOff),
    nullptr, 0,
    // 声明范围与 BlueToolFixup 2.7.2 一致:Monterey → Tahoe。
    // 范围外的系统仍由 Lilu shouldLoad() 拦截;beta 系统可用
    // -apfsverifybeta 或 -lilubetaall 强制启用。
    bootargBeta, arrsize(bootargBeta),
    KernelVersion::Monterey,
    KernelVersion::Tahoe,
    []() { apfsVerifyFixupStart(); }
};
