// Conservative Lilu routing decision model. This does not probe by installing a route.
#pragma once
#include <stdint.h>

namespace APFSVerify {

enum class ExistingRoute : uint8_t { None, Short, Medium, Long, Unknown };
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

// Lilu's x86_64 entry signatures used by its route chain recognizer.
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

// Supported Sonoma→Tahoe x86_64 kernel functions use the standard frame-pointer
// prologue (push rbp; mov rbp, rsp). Do not pin the following push/sub
// instructions: their register selection and frame size vary across builds.
// Lilu still decodes complete instructions at runtime before creating a
// trampoline and fails the route safely if it cannot disassemble the entry.
inline bool isCanonicalCleanPrologue(const uint8_t *prologue, uint32_t size) {
    return prologue && size >= 5 && prologue[0] == 0x55 &&
           prologue[1] == 0x48 && prologue[2] == 0x89 && prologue[3] == 0xe5;
}

// Verify that a complete prologue can be read without crossing the loaded
// Mach-O image boundary. `size` is the mapped image span, not the function size.
inline bool containsImageRange(uint64_t imageBase, uint64_t imageSize,
                               uint64_t address, uint64_t length) {
    if (imageBase == 0 || imageSize < length || address < imageBase)
        return false;
    return address - imageBase <= imageSize - length;
}

inline ExistingRoute classifySupportedEntry(const uint8_t *prologue, uint32_t size) {
    const ExistingRoute route = classifyLiluRoute(prologue, size);
    if (route != ExistingRoute::Unknown)
        return route;
    return isCanonicalCleanPrologue(prologue, size)
        ? ExistingRoute::None : ExistingRoute::Unknown;
}

} // namespace APFSVerify
