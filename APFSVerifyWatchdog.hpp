#pragma once

#include <stdint.h>

namespace APFSVerify {

// The watchdog uses private XNU symbols only to observe the footprint and
// signal the already-tracked bluetoothd process. It never spawns a process:
// launchd restarts bluetoothd after SIGKILL.
constexpr uint64_t kWatchdogThresholdBytes = 51200ULL * 1024ULL;
constexpr uint32_t kWatchdogStartupGraceSeconds = 120;
constexpr uint32_t kWatchdogIntervalSeconds = 5 * 60;
constexpr uint32_t kWatchdogConfirmations = 2;

// A newly observed bluetoothd exec gets a fresh non-zero generation. The
// initial-process scan uses generation 1 only when no exec event won the race.
constexpr uint64_t nextWatchdogExecToken(uint64_t previous, uint32_t pid) {
    uint32_t generation = static_cast<uint32_t>(previous >> 32);
    if (++generation == 0)
        generation = 1;
    return (static_cast<uint64_t>(generation) << 32) | pid;
}

constexpr uint64_t initialWatchdogExecToken(uint32_t pid) {
    return pid ? (1ULL << 32) | pid : 0;
}

enum class WatchdogConnectionState : uint8_t {
    Unknown = 0,
    None = 1,
    Connected = 2,
};

enum class WatchdogAction : uint8_t {
    None = 0,
    RestartBluetoothD = 1,
};

enum class BluetoothRegistryDeviceKind : uint8_t {
    Unknown = 0,
    InternalPseudoSerial = 1,
    ActiveConnection = 2,
};

struct BluetoothRegistryDeviceFacts {
    bool hasConnectionHandle {};
    bool hasBTTTYName {};
    bool serialDeviceType {};
    bool zeroClassOfDevice {};
    bool zeroMaxACLPacketSize {};
};

// IOBluetoothDevice nodes currently accompany active controller links, unlike
// the paired-device list. macOS also publishes an internal incoming-serial
// pseudo-device with a synthetic handle; only the complete known signature is
// ignored. Any partial or unfamiliar shape blocks the watchdog.
inline BluetoothRegistryDeviceKind classifyBluetoothRegistryDevice(
    const BluetoothRegistryDeviceFacts &facts) {
    if (facts.hasBTTTYName) {
        if (facts.serialDeviceType && facts.zeroClassOfDevice &&
            facts.zeroMaxACLPacketSize)
            return BluetoothRegistryDeviceKind::InternalPseudoSerial;
        return BluetoothRegistryDeviceKind::Unknown;
    }
    return facts.hasConnectionHandle
        ? BluetoothRegistryDeviceKind::ActiveConnection
        : BluetoothRegistryDeviceKind::Unknown;
}

struct WatchdogObservation {
    uint64_t generation {};
    bool processAlive {};
    bool footprintKnown {};
    uint64_t footprintBytes {};
    WatchdogConnectionState connections {WatchdogConnectionState::Unknown};
};

struct WatchdogConfig {
    uint64_t thresholdBytes {kWatchdogThresholdBytes};
    uint32_t confirmations {kWatchdogConfirmations};
};

// The policy is deliberately fail-closed: an unknown process, footprint, or
// connection state clears the confirmation sequence and never authorizes a
// signal. A process generation is replaced after every tracked exec.
class WatchdogPolicy {
public:
    WatchdogAction observe(const WatchdogConfig &config,
                           const WatchdogObservation &observation) {
        if (!observation.processAlive || !observation.footprintKnown ||
            observation.generation == 0) {
            highSamples = 0;
            return WatchdogAction::None;
        }

        if (observation.generation != activeGeneration) {
            activeGeneration = observation.generation;
            highSamples = 0;
            restartedCurrentProcess = false;
        }

        if (observation.footprintBytes <= config.thresholdBytes ||
            observation.connections != WatchdogConnectionState::None) {
            highSamples = 0;
            return WatchdogAction::None;
        }

        if (highSamples < UINT32_MAX)
            ++highSamples;
        if (restartedCurrentProcess || highSamples < config.confirmations)
            return WatchdogAction::None;

        return WatchdogAction::RestartBluetoothD;
    }

    // Call only after the signal was actually issued. Keeping this separate
    // from observe() lets the adapter re-check the connection guard first and
    // avoid suppressing a legitimate retry when that final check says "wait".
    void markRestartedCurrentProcess() {
        restartedCurrentProcess = true;
        highSamples = 0;
    }

    uint64_t generation() const { return activeGeneration; }
    uint32_t consecutiveHighSamples() const { return highSamples; }
    bool didRestartCurrentProcess() const { return restartedCurrentProcess; }

private:
    uint64_t activeGeneration {};
    uint32_t highSamples {};
    bool restartedCurrentProcess {};
};

} // namespace APFSVerify
