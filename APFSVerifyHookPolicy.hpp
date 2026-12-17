// Conservative Lilu routing decision model. This does not probe by installing a route.
#pragma once
#include <stdint.h>
#include <string.h>

namespace APFSVerify {

enum class ExistingRoute : uint8_t { None, Short, Medium, Long, Unknown };
enum class SupportedEntry : uint8_t { CSValidatePage24H241, APFSVerify24H241 };
enum class SymbolAvailability : uint8_t { EarlyAddressOnly, SymbolsRetained };
enum class RouteDecision : uint8_t {
    RouteByEarlyAddress,
    RouteBySymbolWithLongMultiRoute,
    RefuseShortRoute,
    RefuseAddressChain,
    RefuseUnknownRoute,
    WaitForAPFSLoad
};

// Both the symbol and early-address paths use routeMultipleLong(). The latter
// must pass the APFS MachInfo index so Lilu can chain medium/slotted routes too.
// Short routes remain forbidden by Lilu; unknown non-Lilu prologues are not
// classified as safe by this policy helper.
inline bool isRouteChainable(ExistingRoute existing) {
    return existing == ExistingRoute::None || existing == ExistingRoute::Medium ||
           existing == ExistingRoute::Long;
}

inline RouteDecision decideApfsVerifyRoute(ExistingRoute existing,
                                           SymbolAvailability symbols) {
    if (existing == ExistingRoute::Unknown) return RouteDecision::RefuseUnknownRoute;
    if (existing == ExistingRoute::Short) return RouteDecision::RefuseShortRoute;
    if (symbols == SymbolAvailability::SymbolsRetained) {
        if (existing == ExistingRoute::None || existing == ExistingRoute::Medium || existing == ExistingRoute::Long)
            return RouteDecision::RouteBySymbolWithLongMultiRoute;
        return RouteDecision::RefuseUnknownRoute;
    }
    if (existing == ExistingRoute::None || existing == ExistingRoute::Medium ||
        existing == ExistingRoute::Long)
        return RouteDecision::RouteByEarlyAddress;
    return RouteDecision::WaitForAPFSLoad;
}

// Lilu's x86_64 entry signatures used by its route chain recognizer. The
// original-entry signatures below are taken from the supplied macOS 15.8.3
// (24H241) BootKernelExtensions.kc. A clean function is None only when its
// complete supported-build signature matches; unknown/foreign detours fail closed.
inline ExistingRoute classifyLiluRoute(const uint8_t *prologue, uint32_t size) {
    if (!prologue || size < 6) return ExistingRoute::Unknown;
    if (prologue[0] == 0xe9) return ExistingRoute::Short;
    if (prologue[0] == 0xff && prologue[1] == 0x25) {
        const uint32_t displacement = uint32_t(prologue[2]) |
            (uint32_t(prologue[3]) << 8) | (uint32_t(prologue[4]) << 16) |
            (uint32_t(prologue[5]) << 24);
        return displacement == 0 ? ExistingRoute::Long : ExistingRoute::Medium;
    }
    return ExistingRoute::Unknown;
}

inline bool matchesSupportedOriginalEntry(const uint8_t *prologue, uint32_t size,
                                          SupportedEntry entry) {
    static constexpr uint8_t csValidatePage[] {
        0x55, 0x48, 0x89, 0xE5, 0x41, 0x57, 0x41, 0x56,
        0x53, 0x48, 0x83, 0xEC, 0x18
    };
    static constexpr uint8_t apfsVnopVerify[] {
        0x55, 0x48, 0x89, 0xE5, 0x41, 0x57, 0x41, 0x56,
        0x41, 0x55, 0x41, 0x54, 0x53, 0x48, 0x83, 0xEC, 0x68
    };
    const uint8_t *expected = nullptr;
    size_t expectedSize = 0;
    switch (entry) {
        case SupportedEntry::CSValidatePage24H241:
            expected = csValidatePage;
            expectedSize = sizeof(csValidatePage);
            break;
        case SupportedEntry::APFSVerify24H241:
            expected = apfsVnopVerify;
            expectedSize = sizeof(apfsVnopVerify);
            break;
    }
    return prologue && size >= expectedSize &&
           memcmp(prologue, expected, expectedSize) == 0;
}

// Verify that a complete prologue can be read without crossing the loaded
// Mach-O image boundary. `size` is the mapped image span, not the function size.
inline bool containsImageRange(uint64_t imageBase, uint64_t imageSize,
                               uint64_t address, uint64_t length) {
    if (imageBase == 0 || imageSize < length || address < imageBase)
        return false;
    return address - imageBase <= imageSize - length;
}

inline ExistingRoute classifySupportedEntry(const uint8_t *prologue, uint32_t size,
                                             SupportedEntry entry) {
    const ExistingRoute route = classifyLiluRoute(prologue, size);
    if (route != ExistingRoute::Unknown)
        return route;
    return matchesSupportedOriginalEntry(prologue, size, entry)
        ? ExistingRoute::None : ExistingRoute::Unknown;
}

} // namespace APFSVerify
