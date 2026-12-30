#include "kern_start.hpp"

#include "../APFSVerifyWatchdog.hpp"
#include "../APFSVerifyCompat.hpp"

#include <IOKit/IORegistryEntry.h>
#include <IOKit/IOService.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSIterator.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSString.h>
#include <mach/mach_time.h>
#include <mach/mach_types.h>
#include <kern/clock.h>
#include <kern/thread_call.h>
#include <sys/errno.h>
#include <sys/kauth.h>
#include <sys/param.h>
#include <sys/proc.h>
#include <sys/signal.h>
#include <sys/vnode.h>
#include <string.h>

using namespace APFSVerify;

namespace {

static IOLock *gStateLock {};
static State gState {};
static uint8_t *gPageScratch {};
static thread_call_t gPublishCall {};
static Diagnostics gDiagnostics {};
static bool gWatchdogEnabled {};
static thread_call_t gWatchdogCall {};
static thread_call_t gWatchdogBootstrapCall {};
static kauth_listener_t gWatchdogExecListener {};
static proc_t gWatchdogProcess {};
static task_t gWatchdogTask {};
static uint64_t gWatchdogExecToken {};
static uint32_t gWatchdogTrackedGeneration {};
static WatchdogPolicy gWatchdogPolicy {};
static bool gWatchdogInitialized {};
static bool gWatchdogInitialScanDone {};
static uint32_t gWatchdogState {};
static uint32_t gWatchdogConnectionState {};
static uint32_t gWatchdogActiveDevices {};
static uint32_t gWatchdogIgnoredDevices {};
static uint32_t gWatchdogUnknownDevices {};
static uint64_t gWatchdogFootprintBytes {};
static uint64_t gWatchdogRestarts {};

using WatchdogProcTask = task_t (*)(proc_t);
using WatchdogTaskFootprint = uint64_t (*)(task_t);
using WatchdogProcessSignal = void (*)(proc_t, int);

static WatchdogProcTask gWatchdogProcTask {};
static WatchdogTaskFootprint gWatchdogTaskFootprint {};
static WatchdogProcessSignal gWatchdogProcessSignal {};
using WatchdogProcIterateCallback = int (*)(proc_t, void *);
using WatchdogProcIterate = void (*)(unsigned int, WatchdogProcIterateCallback,
                                     void *, WatchdogProcIterateCallback, void *);
static WatchdogProcIterate gWatchdogProcIterate {};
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

static const char *gBluetoothFamilyPaths[] {
    "/System/Library/Extensions/IOBluetoothFamily.kext/Contents/MacOS/IOBluetoothFamily"
};
static KernelPatcher::KextInfo gBluetoothFamilyInfo {
    "com.apple.iokit.IOBluetoothFamily", gBluetoothFamilyPaths, 1,
    {true}, {}, KernelPatcher::KextInfo::Unloaded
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
    root->setProperty("BlueToolFixupAPFSVerifyWatchdogEnabled",
        __atomic_load_n(&gWatchdogEnabled, __ATOMIC_RELAXED) ? 1U : 0U, 32);
    root->setProperty("BlueToolFixupAPFSVerifyWatchdogState",
        __atomic_load_n(&gWatchdogState, __ATOMIC_RELAXED), 32);
    root->setProperty("BlueToolFixupAPFSVerifyWatchdogConnectionState",
        __atomic_load_n(&gWatchdogConnectionState, __ATOMIC_RELAXED), 32);
    root->setProperty("BlueToolFixupAPFSVerifyWatchdogActiveDevices",
        __atomic_load_n(&gWatchdogActiveDevices, __ATOMIC_RELAXED), 32);
    root->setProperty("BlueToolFixupAPFSVerifyWatchdogIgnoredDevices",
        __atomic_load_n(&gWatchdogIgnoredDevices, __ATOMIC_RELAXED), 32);
    root->setProperty("BlueToolFixupAPFSVerifyWatchdogUnknownDevices",
        __atomic_load_n(&gWatchdogUnknownDevices, __ATOMIC_RELAXED), 32);
    root->setProperty("BlueToolFixupAPFSVerifyWatchdogBluetoothDKB",
        __atomic_load_n(&gWatchdogFootprintBytes, __ATOMIC_RELAXED) >> 10, 64);
    root->setProperty("BlueToolFixupAPFSVerifyWatchdogRestarts",
        __atomic_load_n(&gWatchdogRestarts, __ATOMIC_RELAXED), 64);
}

enum : uint32_t {
    kWatchdogStateDisabled = 0,
    kWatchdogStateWaitingForProcess = 1,
    kWatchdogStateMonitoring = 2,
    kWatchdogStateHighFootprint = 3,
    kWatchdogStateBlockedByConnectedDevice = 4,
    kWatchdogStateBlockedByUnknownState = 5,
    kWatchdogStateRestartRequested = 6,
    kWatchdogStateUnsupported = 7,
    kWatchdogStateDeferred = 8,
};

struct WatchdogProcessSample {
    bool alive {};
    bool footprintKnown {};
    uint64_t generation {};
    uint64_t footprintBytes {};
};

struct WatchdogConnectionSnapshot {
    WatchdogConnectionState state {WatchdogConnectionState::Unknown};
    uint32_t active {};
    uint32_t ignored {};
    uint32_t unknown {};
};

static bool watchdogPathMatches(const char *path) {
    return path &&
        (strcmp(path, "/usr/sbin/bluetoothd") == 0 ||
         strcmp(path, "/private/usr/sbin/bluetoothd") == 0);
}

static int watchdogExecCallback(kauth_cred_t, void *, kauth_action_t action,
                                uintptr_t, uintptr_t arg1,
                                uintptr_t, uintptr_t) {
    if (action != KAUTH_FILEOP_EXEC)
        return KAUTH_RESULT_ALLOW;

    // kauth_authorize_fileop supplies the resolved path in arg1. Keep this
    // exec-context callback allocation-free and non-blocking: record only the
    // pid/generation token. Process/task lookup, footprint reads, IORegistry
    // walks, and signalling all happen later on the watchdog thread.
    if (!watchdogPathMatches(reinterpret_cast<const char *>(arg1)))
        return KAUTH_RESULT_ALLOW;

    const int pid = proc_selfpid();
    if (pid <= 0)
        return KAUTH_RESULT_ALLOW;

    uint64_t previous = __atomic_load_n(&gWatchdogExecToken, __ATOMIC_RELAXED);
    for (;;) {
        const uint64_t token =
            nextWatchdogExecToken(previous, static_cast<uint32_t>(pid));
        if (__atomic_compare_exchange_n(&gWatchdogExecToken, &previous, token,
                false, __ATOMIC_RELEASE, __ATOMIC_RELAXED))
            break;
    }
    return KAUTH_RESULT_ALLOW;
}

// proc_iterate is deliberately used only on the late watchdog worker path.
// The constants match XNU's PROC_ALLPROCLIST / PROC_NOWAITTRANS and callback
// return contract. If the private symbol is unavailable, watchdog startup fails
// closed rather than silently missing a bluetoothd that was already running.
enum : unsigned int {
    kProcAllProcList = 1U,
    kProcNoWaitTransitions = 4U,
};
enum : int {
    kProcReturned = 0,
    kProcReturnedDone = 1,
};

static int captureExistingBluetoothD(proc_t process, void *) {
    if (!process || proc_exiting(process))
        return kProcReturned;
    const char *name = proc_best_name(process);
    if (!name || strcmp(name, "bluetoothd") != 0)
        return kProcReturned;

    const int pid = proc_pid(process);
    if (pid > 0) {
        uint64_t expected = 0;
        const uint64_t initial = initialWatchdogExecToken(
            static_cast<uint32_t>(pid));
        // KAUTH is registered before this scan. A concurrent/newer exec event
        // wins because this bootstrap token is installed only into an empty slot.
        (void)__atomic_compare_exchange_n(&gWatchdogExecToken, &expected,
            initial, false, __ATOMIC_RELEASE, __ATOMIC_RELAXED);
    }
    return kProcReturnedDone;
}

static WatchdogProcessSample sampleWatchdogProcess() {
    WatchdogProcessSample sample {};

    const uint64_t token = __atomic_load_n(&gWatchdogExecToken, __ATOMIC_ACQUIRE);
    const uint32_t observedGeneration = static_cast<uint32_t>(token >> 32);
    const uint32_t observedPid = static_cast<uint32_t>(token);

    if (gWatchdogProcess &&
        (gWatchdogTrackedGeneration != observedGeneration ||
         proc_exiting(gWatchdogProcess))) {
        if (gWatchdogTask)
            task_deallocate(gWatchdogTask);
        (void)proc_rele(gWatchdogProcess);
        gWatchdogProcess = nullptr;
        gWatchdogTask = nullptr;
        gWatchdogTrackedGeneration = 0;
    }

    if (!gWatchdogProcess && observedPid != 0) {
        proc_t process = proc_find(static_cast<int>(observedPid));
        if (process) {
            const char *name = proc_best_name(process);
            if (name && strcmp(name, "bluetoothd") == 0) {
                task_t task = gWatchdogProcTask(process);
                if (task) {
                    task_reference(task);
                    gWatchdogProcess = process;
                    gWatchdogTask = task;
                    gWatchdogTrackedGeneration = observedGeneration;
                    process = nullptr;
                }
            }
            if (process)
                (void)proc_rele(process);
        }
    }

    if (gWatchdogProcess && gWatchdogTask &&
        gWatchdogTrackedGeneration == observedGeneration) {
        sample.alive = true;
        sample.generation = gWatchdogTrackedGeneration;
        const uint64_t footprint = gWatchdogTaskFootprint(gWatchdogTask);
        // A footprint beyond one pebibyte means the private ABI returned
        // an unexpected value. Leave it unknown rather than acting on it.
        if (footprint <= (1ULL << 50)) {
            sample.footprintKnown = true;
            sample.footprintBytes = footprint;
        }
    }
    return sample;
}

static bool watchdogNumberEqualsZero(IOService *service, const char *key) {
    OSNumber *number = OSDynamicCast(OSNumber, service->getProperty(key));
    return number && number->unsigned64BitValue() == 0;
}

static WatchdogConnectionSnapshot queryWatchdogConnections() {
    WatchdogConnectionSnapshot snapshot {};
    OSDictionary *matching = IOService::serviceMatching("IOBluetoothDevice");
    if (!matching)
        return snapshot;

    OSIterator *iterator = IOService::getMatchingServices(matching);
    matching->release();
    if (!iterator)
        return snapshot;

    while (OSObject *object = iterator->getNextObject()) {
        IOService *service = OSDynamicCast(IOService, object);
        if (!service) {
            ++snapshot.unknown;
            continue;
        }

        BluetoothRegistryDeviceFacts facts {};
        facts.hasConnectionHandle =
            OSDynamicCast(OSNumber, service->getProperty("ConnectionHandle")) != nullptr;
        OSString *name = OSDynamicCast(OSString, service->getProperty("BTTTYName"));
        facts.hasBTTTYName = name != nullptr;
        OSString *type = OSDynamicCast(OSString, service->getProperty("DeviceType"));
        facts.serialDeviceType = type && type->isEqualTo("Serial");
        facts.zeroClassOfDevice = watchdogNumberEqualsZero(service, "ClassOfDevice");
        facts.zeroMaxACLPacketSize =
            watchdogNumberEqualsZero(service, "MaxACLPacketSize");

        switch (classifyBluetoothRegistryDevice(facts)) {
            case BluetoothRegistryDeviceKind::InternalPseudoSerial:
                ++snapshot.ignored;
                break;
            case BluetoothRegistryDeviceKind::ActiveConnection:
                ++snapshot.active;
                break;
            case BluetoothRegistryDeviceKind::Unknown:
            default:
                ++snapshot.unknown;
                break;
        }
    }

    const bool complete = iterator->isValid();
    iterator->release();
    if (!complete || snapshot.unknown) {
        snapshot.state = WatchdogConnectionState::Unknown;
    } else if (snapshot.active) {
        snapshot.state = WatchdogConnectionState::Connected;
    } else {
        snapshot.state = WatchdogConnectionState::None;
    }
    return snapshot;
}

static void storeWatchdogConnectionDiagnostics(
    const WatchdogConnectionSnapshot &snapshot) {
    __atomic_store_n(&gWatchdogConnectionState,
        static_cast<uint32_t>(snapshot.state), __ATOMIC_RELAXED);
    __atomic_store_n(&gWatchdogActiveDevices, snapshot.active, __ATOMIC_RELAXED);
    __atomic_store_n(&gWatchdogIgnoredDevices, snapshot.ignored, __ATOMIC_RELAXED);
    __atomic_store_n(&gWatchdogUnknownDevices, snapshot.unknown, __ATOMIC_RELAXED);
}

static bool signalWatchdogProcess(uint64_t generation) {
    const uint64_t token = __atomic_load_n(&gWatchdogExecToken, __ATOMIC_ACQUIRE);
    if (static_cast<uint32_t>(token >> 32) != generation)
        return false;
    if (!gWatchdogProcess || gWatchdogTrackedGeneration != generation ||
        proc_exiting(gWatchdogProcess))
        return false;

    gWatchdogProcessSignal(gWatchdogProcess, SIGKILL);
    return true;
}

static void evaluateKernelWatchdog() {
    const WatchdogConfig config {};
    const WatchdogProcessSample sample = sampleWatchdogProcess();
    WatchdogConnectionSnapshot connections = queryWatchdogConnections();

    __atomic_store_n(&gWatchdogFootprintBytes,
        sample.footprintKnown ? sample.footprintBytes : 0, __ATOMIC_RELAXED);
    storeWatchdogConnectionDiagnostics(connections);

    WatchdogObservation observation {};
    observation.generation = sample.generation;
    observation.processAlive = sample.alive;
    observation.footprintKnown = sample.footprintKnown;
    observation.footprintBytes = sample.footprintBytes;
    observation.connections = connections.state;
    const WatchdogAction action = gWatchdogPolicy.observe(config, observation);

    uint32_t state = kWatchdogStateMonitoring;
    if (!sample.alive) {
        state = kWatchdogStateWaitingForProcess;
    } else if (!sample.footprintKnown) {
        state = kWatchdogStateBlockedByUnknownState;
    } else if (action == WatchdogAction::RestartBluetoothD) {
        // Re-check immediately before signalling to narrow the disconnect /
        // connect race. A changed answer leaves the process alive and feeds
        // the new state back into the policy to clear its confirmation.
        connections = queryWatchdogConnections();
        storeWatchdogConnectionDiagnostics(connections);
        if (connections.state != WatchdogConnectionState::None) {
            observation.connections = connections.state;
            (void)gWatchdogPolicy.observe(config, observation);
            state = connections.state == WatchdogConnectionState::Connected
                ? kWatchdogStateBlockedByConnectedDevice
                : kWatchdogStateBlockedByUnknownState;
        } else if (!signalWatchdogProcess(sample.generation)) {
            state = kWatchdogStateMonitoring;
        } else {
            gWatchdogPolicy.markRestartedCurrentProcess();
            incrementSaturatedAtomic(gWatchdogRestarts);
            state = kWatchdogStateRestartRequested;
            SYSLOG(MODULE_SHORT,
                "watchdog restarted bluetoothd after footprint %llu KiB > %llu KiB",
                sample.footprintBytes >> 10,
                config.thresholdBytes >> 10);
        }
    } else if (sample.footprintBytes > config.thresholdBytes &&
               connections.state == WatchdogConnectionState::Connected) {
        state = kWatchdogStateBlockedByConnectedDevice;
    } else if (sample.footprintBytes > config.thresholdBytes &&
               connections.state == WatchdogConnectionState::Unknown) {
        state = kWatchdogStateBlockedByUnknownState;
    } else if (gWatchdogPolicy.consecutiveHighSamples()) {
        state = kWatchdogStateHighFootprint;
    }

    __atomic_store_n(&gWatchdogState, state, __ATOMIC_RELAXED);
    requestPublish();
}

static void watchdogPoll(thread_call_param_t, thread_call_param_t) {
    if (!__atomic_load_n(&gWatchdogEnabled, __ATOMIC_ACQUIRE))
        return;

    if (!__atomic_load_n(&gWatchdogInitialScanDone, __ATOMIC_ACQUIRE)) {
        // The initial process walk runs after KAUTH registration, on the
        // low-priority worker rather than in a Lilu/kext-load callback.
        gWatchdogProcIterate(kProcAllProcList | kProcNoWaitTransitions,
            captureExistingBluetoothD, nullptr, nullptr, nullptr);
        __atomic_store_n(&gWatchdogInitialScanDone, true, __ATOMIC_RELEASE);
    }

    evaluateKernelWatchdog();

    uint64_t interval = 0;
    clock_interval_to_absolutetime_interval(kWatchdogIntervalSeconds,
                                            1000000000U, &interval);
    thread_call_enter_delayed(gWatchdogCall, mach_absolute_time() + interval);
}

static bool plausibleKernelFunction(mach_vm_address_t address) {
    return address >= 0xffffff8000000000ULL;
}

static void disableUnsupportedWatchdog(const char *reason) {
    __atomic_store_n(&gWatchdogEnabled, false, __ATOMIC_RELEASE);
    __atomic_store_n(&gWatchdogState, kWatchdogStateUnsupported, __ATOMIC_RELAXED);
    SYSLOG(MODULE_SHORT,
        "watchdog disabled safely: %s; no bluetoothd process will be signalled",
        reason);
    requestPublish();
}

static void watchdogBootstrap(thread_call_param_t, thread_call_param_t) {
    // This callback runs after the startup grace period. KAUTH registration and
    // the recurring worker allocation are intentionally kept out of the early
    // Lilu/Kext load callback.
    if (gWatchdogBootstrapCall) {
        (void)thread_call_free(gWatchdogBootstrapCall);
        gWatchdogBootstrapCall = nullptr;
    }

    gWatchdogCall = thread_call_allocate_with_priority(
        watchdogPoll, nullptr, THREAD_CALL_PRIORITY_LOW);
    if (!gWatchdogCall) {
        gWatchdogProcTask = nullptr;
        gWatchdogTaskFootprint = nullptr;
        gWatchdogProcessSignal = nullptr;
        gWatchdogProcIterate = nullptr;
        disableUnsupportedWatchdog("watchdog worker allocation failed after startup grace period");
        return;
    }

    gWatchdogExecListener =
        kauth_listen_scope(KAUTH_SCOPE_FILEOP, watchdogExecCallback, nullptr);
    if (!gWatchdogExecListener) {
        (void)thread_call_free(gWatchdogCall);
        gWatchdogCall = nullptr;
        gWatchdogProcTask = nullptr;
        gWatchdogTaskFootprint = nullptr;
        gWatchdogProcessSignal = nullptr;
        gWatchdogProcIterate = nullptr;
        disableUnsupportedWatchdog("exec tracking listener registration failed");
        return;
    }

    __atomic_store_n(&gWatchdogState, kWatchdogStateWaitingForProcess,
        __ATOMIC_RELAXED);
    __atomic_store_n(&gWatchdogEnabled, true, __ATOMIC_RELEASE);
    DBGLOG(MODULE_SHORT,
        "kernel watchdog activated after startup grace: threshold=%llu KiB interval=%u s confirmations=%u",
        kWatchdogThresholdBytes >> 10, kWatchdogIntervalSeconds,
        kWatchdogConfirmations);
    requestPublish();

    // The first low-priority poll scans existing processes after listener
    // registration, so it cannot miss an EXEC that races with the scan.
    thread_call_enter(gWatchdogCall);
}

static void initializeKernelWatchdog(KernelPatcher &patcher) {
    if (__atomic_exchange_n(&gWatchdogInitialized, true, __ATOMIC_ACQ_REL))
        return;

    if (!withinSupportedKernelRange(static_cast<uint32_t>(getKernelVersion()))) {
        disableUnsupportedWatchdog("kernel version is outside the tested range");
        return;
    }

    auto resolve = [&patcher](const char *name) {
        mach_vm_address_t address =
            patcher.solveSymbol(KernelPatcher::KernelID, name);
        patcher.clearError();
        return plausibleKernelFunction(address) ? address : 0;
    };
    const mach_vm_address_t procTask = resolve("_proc_task");
    const mach_vm_address_t footprint = resolve("_get_task_phys_footprint");
    const mach_vm_address_t processSignal = resolve("_psignal");
    const mach_vm_address_t procIterate = resolve("_proc_iterate");
    if (!procTask || !footprint || !processSignal || !procIterate) {
        disableUnsupportedWatchdog(
            "required private kernel symbols are unavailable or invalid");
        return;
    }

    gWatchdogProcTask = reinterpret_cast<WatchdogProcTask>(procTask);
    gWatchdogTaskFootprint = reinterpret_cast<WatchdogTaskFootprint>(footprint);
    gWatchdogProcessSignal = reinterpret_cast<WatchdogProcessSignal>(processSignal);
    gWatchdogProcIterate = reinterpret_cast<WatchdogProcIterate>(procIterate);

    // Only a single delayed bootstrap call is allocated here. The KAUTH
    // listener and recurring worker are created later, after the grace period.
    gWatchdogBootstrapCall = thread_call_allocate_with_priority(
        watchdogBootstrap, nullptr, THREAD_CALL_PRIORITY_LOW);
    if (!gWatchdogBootstrapCall) {
        gWatchdogProcTask = nullptr;
        gWatchdogTaskFootprint = nullptr;
        gWatchdogProcessSignal = nullptr;
        gWatchdogProcIterate = nullptr;
        disableUnsupportedWatchdog("deferred bootstrap allocation failed");
        return;
    }

    uint64_t grace = 0;
    clock_interval_to_absolutetime_interval(kWatchdogStartupGraceSeconds,
                                            1000000000U, &grace);
    thread_call_enter_delayed(gWatchdogBootstrapCall,
        mach_absolute_time() + grace);
    DBGLOG(MODULE_SHORT,
        "watchdog bootstrap deferred by %u seconds until after Bluetooth kext load",
        kWatchdogStartupGraceSeconds);
    requestPublish();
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

template <typename Args>
static int patchedAPFSVerifyImpl(Args *args, int (*original)(Args *)) {
    if (!original)
        return EINVAL;
    const uintptr_t token = args && args->vp ? reinterpret_cast<uintptr_t>(args->vp) : 0;
    const uint32_t generation = args && args->vp ? vnode_vid(static_cast<vnode_t>(args->vp)) : 0;
    const RuntimeOps ops = runtimeOps();
    // Sonoma→Tahoe 的 mapped-data 回退都使用 flags 6;Tahoe 新增的
    // PRECOMPUTED(8/10)保存预计算校验数据,继续透传。
    const bool flagsSupported = supportsFileDataVerificationFlagsForKernel(
        args ? args->flags : -1, static_cast<uint32_t>(getKernelVersion()));
    const int result = runApfsVerify(gState, ops, token, generation, args,
        &gDiagnostics, flagsSupported,
        [&](Args *verifyArgs) {
            return original(verifyArgs);
        });
    requestPublish();
    return result;
}

static int patchedAPFSVerifyBase(VerifyArgsBase *args) {
    return patchedAPFSVerifyImpl(args,
        FunctionCast(patchedAPFSVerifyBase, gOriginalAPFSVerify));
}

static int patchedAPFSVerifyTahoe(VerifyArgsTahoe *args) {
    return patchedAPFSVerifyImpl(args,
        FunctionCast(patchedAPFSVerifyTahoe, gOriginalAPFSVerify));
}

static mach_vm_address_t apfsVerifyHookAddress(uint32_t kernelMajor) {
    return verifyArgsKindForKernel(kernelMajor) == VerifyArgsKind::Tahoe80
        ? reinterpret_cast<mach_vm_address_t>(&patchedAPFSVerifyTahoe)
        : reinterpret_cast<mach_vm_address_t>(&patchedAPFSVerifyBase);
}

static bool routeAPFSVerify(KernelPatcher &patcher, size_t index,
                            const char *symbol, mach_vm_address_t from,
                            mach_vm_address_t address, size_t size,
                            uint32_t kernelMajor) {
    KernelPatcher::RouteRequest request(
        symbol, apfsVerifyHookAddress(kernelMajor), gOriginalAPFSVerify);
    if (!symbol)
        request.from = from;
    patcher.clearError();
    const bool installed = patcher.routeMultipleLong(index, &request, 1, address, size);
    if (!installed) {
        gOriginalAPFSVerify = 0;
        patcher.clearError();
    }
    return installed;
}

static const uint8_t *readRunningKC(void *, uint64_t address, uint64_t) {
    return reinterpret_cast<const uint8_t *>(address);
}

static void findEarlyAPFSVerify() {
    gEarlyAPFSVerify = 0;
    MachInfo *kernel = MachInfo::create();
    if (!kernel) {
        DBGLOG(MODULE_SHORT, "cannot allocate MachInfo for Boot KC lookup");
        return;
    }
    const mach_vm_address_t kernelBase = kernel->findKernelBase();
    MachInfo::deleter(kernel);
    uint64_t symbol = 0;
    if (kernelBase && findKCSymbol(nullptr, readRunningKC, kernelBase,
            "com.apple.filesystems.apfs", "_apfs_vnop_verify", symbol) == KCSymbolResult::Found) {
        gEarlyAPFSVerify = symbol;
        DBGLOG(MODULE_SHORT, "resolved _apfs_vnop_verify from Boot KC at %llx", symbol);
    } else {
        DBGLOG(MODULE_SHORT, "Boot KC lookup did not resolve _apfs_vnop_verify");
    }
}

static void installAPFSVerifyHook(KernelPatcher &patcher, size_t index,
                                  mach_vm_address_t address, size_t size);

static void bluetoothFamilyLoaded(void *, KernelPatcher &patcher,
                                  size_t index, mach_vm_address_t, size_t) {
    if (index != gBluetoothFamilyInfo.loadIndex)
        return;
    initializeKernelWatchdog(patcher);
}

static void patcherLoaded(void *, KernelPatcher &patcher) {
    // Watchdog activation is intentionally absent here. It is attached to the
    // later IOBluetoothFamily load callback so APFS hook setup never waits for
    // private process-symbol resolution, KAUTH registration, or worker setup.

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
        reinterpret_cast<const uint8_t *>(csAddress), 17);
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
        DBGLOG(MODULE_SHORT, "_cs_validate_page hook installed");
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

    // 声明范围为 Sonoma→Tahoe。Sonoma/Sequoia 使用 72 字节基布局,
    // Tahoe 使用追加 verifyKind 的 80 字节布局;入口序言由运行时分类器识别。
    const uint32_t kernelMajor = static_cast<uint32_t>(getKernelVersion());
    if (!apfsVerifyAllowedOnKernel(kernelMajor)) {
        setHookStatus(gDiagnostics.apfsVerifyHook, HookStatus::UnsupportedKernel);
        SYSLOG(MODULE_SHORT,
            "APFS verify hook unsupported on kernel %u; page tracking only",
            kernelMajor);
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
            reinterpret_cast<const uint8_t *>(byName), 17);
        if (isRouteChainable(route)) {
            installed = routeAPFSVerify(patcher, index, "_apfs_vnop_verify", 0,
                                        address, size, kernelMajor);
        }
    } else if (early) {
        const ExistingRoute route = classifySupportedEntry(
            reinterpret_cast<const uint8_t *>(early), 17);
        if (isRouteChainable(route)) {
            // RouteRequest with a null symbol preserves the pre-resolved address.
            // routeMultipleLong supplies the APFS MachInfo to Lilu's chain logic,
            // including its address-slot handling for an existing medium route.
            installed = routeAPFSVerify(patcher, index, nullptr, early,
                                        address, size, kernelMajor);
        }
    }

    if (installed)
        setHookStatus(gDiagnostics.apfsVerifyHook, HookStatus::Installed);
    else if (!byName && !early)
        setHookStatus(gDiagnostics.apfsVerifyHook, HookStatus::SymbolNotFound);
    else if ((byName && classifySupportedEntry(
                           reinterpret_cast<const uint8_t *>(byName), 17) == ExistingRoute::Short) ||
             (early && classifySupportedEntry(
                           reinterpret_cast<const uint8_t *>(early), 17) == ExistingRoute::Short))
        setHookStatus(gDiagnostics.apfsVerifyHook, HookStatus::UnsupportedShortJump);
    else
        setHookStatus(gDiagnostics.apfsVerifyHook, HookStatus::UnsafeExistingHook);
    if (installed)
        DBGLOG(MODULE_SHORT, "APFS verify hook installed");
    else
        SYSLOG(MODULE_SHORT, "APFS verify hook not installed safely");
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

    __atomic_store_n(&gWatchdogState, kWatchdogStateDeferred, __ATOMIC_RELAXED);
    lilu.onPatcherLoadForce(patcherLoaded);
    lilu.onKextLoadForce(&gAPFSInfo, 1, apfsLoaded);
    if (lilu.onKextLoad(&gBluetoothFamilyInfo, 1, bluetoothFamilyLoaded) !=
        LiluAPI::Error::NoError) {
        disableUnsupportedWatchdog("could not register the deferred Bluetooth kext callback");
    }
    requestPublish();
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
    // Sonoma→Tahoe 连续声明。范围外系统由 Lilu shouldLoad() 拦截;
    // -apfsverifybeta 只越过这一层,不会绕过 APFS hook 的主版本门禁。
    bootargBeta, arrsize(bootargBeta),
    KernelVersion::Sonoma,
    KernelVersion::Tahoe,
    []() { apfsVerifyFixupStart(); }
};
