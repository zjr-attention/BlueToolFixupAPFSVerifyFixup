#include "../APFSVerifyWatchdog.hpp"

#include <cassert>
#include <cstdint>
#include <iostream>

using namespace APFSVerify;

static WatchdogObservation highObservation(uint64_t generation) {
    WatchdogObservation observation {};
    observation.generation = generation;
    observation.processAlive = true;
    observation.footprintKnown = true;
    observation.footprintBytes = kWatchdogThresholdBytes + 1;
    observation.connections = WatchdogConnectionState::None;
    return observation;
}

static void testRegistryClassification() {
    BluetoothRegistryDeviceFacts pseudo {};
    pseudo.hasConnectionHandle = true;
    pseudo.hasBTTTYName = true;
    pseudo.serialDeviceType = true;
    pseudo.zeroClassOfDevice = true;
    pseudo.zeroMaxACLPacketSize = true;
    assert(classifyBluetoothRegistryDevice(pseudo) ==
           BluetoothRegistryDeviceKind::InternalPseudoSerial);

    BluetoothRegistryDeviceFacts active {};
    active.hasConnectionHandle = true;
    assert(classifyBluetoothRegistryDevice(active) ==
           BluetoothRegistryDeviceKind::ActiveConnection);

    BluetoothRegistryDeviceFacts bleWithZeroClass = active;
    bleWithZeroClass.zeroClassOfDevice = true;
    bleWithZeroClass.zeroMaxACLPacketSize = true;
    assert(classifyBluetoothRegistryDevice(bleWithZeroClass) ==
           BluetoothRegistryDeviceKind::ActiveConnection);

    BluetoothRegistryDeviceFacts partialPseudo {};
    partialPseudo.hasBTTTYName = true;
    partialPseudo.hasConnectionHandle = true;
    assert(classifyBluetoothRegistryDevice(partialPseudo) ==
           BluetoothRegistryDeviceKind::Unknown);

    BluetoothRegistryDeviceFacts withoutHandle {};
    assert(classifyBluetoothRegistryDevice(withoutHandle) ==
           BluetoothRegistryDeviceKind::Unknown);
}

static void testConfirmationAndConnectionGuard() {
    WatchdogPolicy policy {};
    const WatchdogConfig config {};
    assert(kWatchdogStartupGraceSeconds == 120);
    assert(kWatchdogIntervalSeconds == 300);

    assert(policy.observe(config, highObservation(7)) == WatchdogAction::None);
    assert(policy.consecutiveHighSamples() == 1);

    WatchdogObservation connected = highObservation(7);
    connected.connections = WatchdogConnectionState::Connected;
    assert(policy.observe(config, connected) == WatchdogAction::None);
    assert(policy.consecutiveHighSamples() == 0);

    assert(policy.observe(config, highObservation(7)) == WatchdogAction::None);
    WatchdogObservation unknown = highObservation(7);
    unknown.connections = WatchdogConnectionState::Unknown;
    assert(policy.observe(config, unknown) == WatchdogAction::None);
    assert(policy.consecutiveHighSamples() == 0);

    assert(policy.observe(config, highObservation(7)) == WatchdogAction::None);
    assert(policy.observe(config, highObservation(7)) ==
           WatchdogAction::RestartBluetoothD);
    assert(!policy.didRestartCurrentProcess());
    policy.markRestartedCurrentProcess();
    assert(policy.didRestartCurrentProcess());

    // One signal per process generation is enough; launchd owns the respawn.
    assert(policy.observe(config, highObservation(7)) == WatchdogAction::None);
    assert(policy.observe(config, highObservation(7)) == WatchdogAction::None);

    // The callback assigns a new generation for the replacement process.
    assert(policy.observe(config, highObservation(8)) == WatchdogAction::None);
    assert(policy.observe(config, highObservation(8)) ==
           WatchdogAction::RestartBluetoothD);
    policy.markRestartedCurrentProcess();
}

static void testExecTokenBootstrap() {
    const uint64_t initial = initialWatchdogExecToken(4242);
    assert(static_cast<uint32_t>(initial >> 32) == 1);
    assert(static_cast<uint32_t>(initial) == 4242);
    assert(initialWatchdogExecToken(0) == 0);

    const uint64_t next = nextWatchdogExecToken(initial, 4343);
    assert(static_cast<uint32_t>(next >> 32) == 2);
    assert(static_cast<uint32_t>(next) == 4343);

    const uint64_t wrapped = nextWatchdogExecToken(0xFFFFFFFF00000001ULL, 4444);
    assert(static_cast<uint32_t>(wrapped >> 32) == 1);
    assert(static_cast<uint32_t>(wrapped) == 4444);
}

static void testFailClosedObservations() {
    WatchdogPolicy policy {};
    const WatchdogConfig config {};
    assert(policy.observe(config, highObservation(1)) == WatchdogAction::None);

    WatchdogObservation noProcess = highObservation(1);
    noProcess.processAlive = false;
    assert(policy.observe(config, noProcess) == WatchdogAction::None);
    assert(policy.consecutiveHighSamples() == 0);

    WatchdogObservation unknownFootprint = highObservation(1);
    unknownFootprint.footprintKnown = false;
    assert(policy.observe(config, unknownFootprint) == WatchdogAction::None);
    assert(policy.observe(config, highObservation(1)) == WatchdogAction::None);

    WatchdogObservation low = highObservation(1);
    low.footprintBytes = kWatchdogThresholdBytes;
    assert(policy.observe(config, low) == WatchdogAction::None);
    assert(policy.consecutiveHighSamples() == 0);
    assert(policy.observe(config, highObservation(1)) == WatchdogAction::None);
}

int main() {
    testRegistryClassification();
    testConfirmationAndConnectionGuard();
    testFailClosedObservations();
    testExecTokenBootstrap();
    std::cout << "watchdog policy tests passed\n";
    return 0;
}
