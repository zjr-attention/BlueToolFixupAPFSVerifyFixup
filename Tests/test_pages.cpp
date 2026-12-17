#include "../APFSVerifyPages.hpp"
#include "../APFSVerifyBuffer.hpp"
#include "../APFSVerifyDiagnostics.hpp"
#include "../APFSVerifyHookPolicy.hpp"
#include "../APFSVerifyPageCapture.hpp"
#include <cassert>
#include <cstdint>
#include <cstring>
#include <limits>
#include <iostream>
#include <cstdlib>
using namespace APFSVerify;

static PageRecord *testAllocate(void *) {
    return static_cast<PageRecord *>(std::malloc(sizeof(PageRecord)));
}
static void testFree(void *, PageRecord *record) { std::free(record); }
struct TestPageTable {
    TargetPages pages{};
    TestPageTable() { assert(initializePageTable(pages, testAllocate, testFree, nullptr)); }
    ~TestPageTable() { destroyPageTable(pages); }
};

static void testRecordAndRestore() {
    TestPageTable table;
    TargetPages &pages = table.pages;
    std::uint8_t before[kPageSize]{}, after[kPageSize]{};
    std::memset(before, 0x11, sizeof before);
    std::memcpy(after, before, sizeof after);
    std::memset(after + 0x900, 0x22, 20);
    assert(recordPatchedPage(pages, 0x2000, before, after));
    assert(pages.count == 1);
    PageRecord copied{};
    assert(!getPatchedPage(pages, 0x2000, after, kPageSize - 1, copied));
    assert(getPatchedPage(pages, 0x2000, after, kPageSize, copied));
    assert(recordPatchedPage(pages, 0x2000, before, after));
    assert(pages.count == 1);

    std::uint8_t block[6000]{};
    // buffer starts 0x2800, so page overlap is [0x2800, 0x3000)
    std::memcpy(block, after + 0x800, 0x800);
    assert(holdsPatchedBytes(pages, 0x2800, block, sizeof block));
    assert(restoreOriginalBytes(pages, 0x2800, block, sizeof block) == 1);
    assert(std::memcmp(block, before + 0x800, 0x800) == 0);
}

static void testTwoPagesAndPartialMismatch() {
    TestPageTable table;
    TargetPages &pages = table.pages;
    std::uint8_t original[kPageSize]{}, patchedA[kPageSize]{}, patchedB[kPageSize]{};
    std::memset(original, 0x31, sizeof original);
    std::memcpy(patchedA, original, sizeof original);
    std::memcpy(patchedB, original, sizeof original);
    patchedA[7] = 0x41; patchedB[9] = 0x42;
    assert(recordPatchedPage(pages, 0x1000, original, patchedA));
    assert(recordPatchedPage(pages, 0x2000, original, patchedB));
    std::uint8_t block[2 * kPageSize];
    std::memcpy(block, patchedA, kPageSize);
    std::memcpy(block + kPageSize, patchedB, kPageSize);
    assert(restoreOriginalBytes(pages, 0x1000, block, sizeof block) == 2);
    assert(std::memcmp(block, original, kPageSize) == 0);
    assert(std::memcmp(block + kPageSize, original, kPageSize) == 0);

    std::memcpy(block, patchedA, kPageSize);
    block[7] ^= 1; // mismatched page must not be overwritten
    assert(restoreOriginalBytes(pages, 0x1000, block, kPageSize) == 0);

    // One APFS verification range can span multiple patched pages. If any
    // overlapping page is stale, no other page in that same range is restored.
    std::memcpy(block, patchedA, kPageSize);
    std::memcpy(block + kPageSize, patchedB, kPageSize);
    block[kPageSize + 9] ^= 1;
    assert(!holdsPatchedBytes(pages, 0x1000, block, sizeof block));
    assert(restoreOriginalBytes(pages, 0x1000, block, sizeof block) == 0);
    assert(block[7] == patchedA[7]);
}

static void testOverflowAndCapacity() {
    Overlap o{};
    assert(!overlapOf(0x1000, std::numeric_limits<std::uint64_t>::max() - 2, 8, o));
    assert(!overlapOf(0x1001, 0x1000, 10, o));
    TestPageTable table;
    TargetPages &pages = table.pages;
    std::uint8_t a[kPageSize]{}, b[kPageSize]{};
    b[0] = 1;
    for (std::size_t i = 0; i < kMaxPatchedPagesPerTarget; ++i)
        assert(recordPatchedPage(pages, i * kPageSize, a, b));
    assert(!recordPatchedPage(pages, kMaxPatchedPagesPerTarget * kPageSize, a, b));
    assert(pages.count == kMaxPatchedPagesPerTarget && pages.overflowCount == 1);
}

// The cumulative unrecorded-page counter must track the overflow gauge by
// delta: monotonic growth accumulates, a re-bound identity that resets the
// gauge never double-counts, and repeated observations of an unchanged gauge
// add nothing.
static void testUnrecordedAccounting() {
    UnrecordedAccounting accounting{};
    accountOverflowDelta(accounting, 0);
    assert(accounting.cumulative == 0);

    accountOverflowDelta(accounting, 3);
    assert(accounting.cumulative == 3);

    // Repeated publishes of the same gauge add nothing.
    accountOverflowDelta(accounting, 3);
    accountOverflowDelta(accounting, 3);
    assert(accounting.cumulative == 3);

    // Growth accumulates by delta only.
    accountOverflowDelta(accounting, 7);
    assert(accounting.cumulative == 7);

    // A re-bound identity zeroes the per-target gauge; the cumulative value
    // tracks the new gauge instead of adding the reset delta on top.
    accountOverflowDelta(accounting, 1);
    assert(accounting.cumulative == 1);
    accountOverflowDelta(accounting, 4);
    assert(accounting.cumulative == 4);
}

static void testIdentityIsolation() {
    TargetState btld{}, bluetool{};
    assert(initializePageTable(btld.pages, testAllocate, testFree, nullptr));
    assert(initializePageTable(bluetool.pages, testAllocate, testFree, nullptr));
    assert(bindIdentity(btld, 0x100, 7));
    assert(bindIdentity(bluetool, 0x200, 3));
    std::uint8_t a[kPageSize]{}, b[kPageSize]{}; b[0] = 1;
    assert(recordPatchedPage(btld.pages, 0, a, b));
    assert(recordPatchedPage(bluetool.pages, 0, a, b));
    assert(bindIdentity(btld, 0x101, 8));
    assert(btld.pages.count == 0);
    assert(bluetool.pages.count == 1);
    destroyPageTable(btld.pages);
    destroyPageTable(bluetool.pages);
}


static void testPageOverlapIsAllOrNothing() {
    TestPageTable table;
    TargetPages &pages = table.pages;
    std::uint8_t original[kPageSize]{}, patched[kPageSize]{};
    std::memset(original, 0x51, sizeof original);
    std::memcpy(patched, original, sizeof patched);
    patched[100] = 0x61;
    patched[200] = 0x62;
    assert(recordPatchedPage(pages, 0x4000, original, patched));

    std::uint8_t block[kPageSize];
    std::memcpy(block, patched, sizeof block);
    block[200] ^= 0x01; // One changed patch byte no longer matches.
    assert(!holdsPatchedBytes(pages, 0x4000, block, sizeof block));
    assert(restoreOriginalBytes(pages, 0x4000, block, sizeof block) == 0);
    assert(block[100] == patched[100]); // No partial restoration occurred.

    std::memcpy(block, patched, sizeof block);
    assert(holdsPatchedBytes(pages, 0x4000, block, sizeof block));
    assert(restoreOriginalBytes(pages, 0x4000, block, sizeof block) == 1);
    assert(std::memcmp(block, original, sizeof block) == 0);
}

static void testStateTargetSelection() {
    State state{};
    assert(stateFor(state, Target::BluetoothD) == &state.targets[0]);
    assert(stateFor(state, Target::BlueTool) == &state.targets[1]);
    assert(stateFor(state, static_cast<Target>(2)) == nullptr);
    assert(stateFor(static_cast<const State &>(state), Target::BlueTool) == &state.targets[1]);
}


static void testVerificationCopyAdapter() {
    TestPageTable table;
    TargetPages &pages = table.pages;
    std::uint8_t original[kPageSize]{}, patched[kPageSize]{};
    std::memset(original, 0x71, sizeof original);
    std::memcpy(patched, original, sizeof patched);
    patched[31] = 0x72;
    patched[32] = 0x73;
    assert(recordPatchedPage(pages, 0x8000, original, patched));

    std::uint8_t scratch[kPageSize]{};
    const auto result = prepareVerificationCopy(
        pages, 0x8000, patched, sizeof patched, scratch, sizeof scratch);
    assert(result.status == BufferPreparation::CopyPrepared);
    assert(result.restoredPageOverlaps == 1);
    assert(std::memcmp(scratch, original, sizeof scratch) == 0);
    assert(std::memcmp(patched, original, sizeof patched) != 0); // Source untouched.

    std::uint8_t tooSmall[kPageSize - 1]{};
    const auto invalid = prepareVerificationCopy(
        pages, 0x8000, patched, sizeof patched, tooSmall, sizeof tooSmall);
    assert(invalid.status == BufferPreparation::InvalidArgument);

    std::uint8_t unchanged[kPageSize]{};
    std::memcpy(unchanged, original, sizeof unchanged);
    const auto noMatch = prepareVerificationCopy(
        pages, 0x8000, unchanged, sizeof unchanged, scratch, sizeof scratch);
    assert(noMatch.status == BufferPreparation::NoMatchingPatch);
    assert(std::memcmp(scratch, original, sizeof scratch) == 0);
}

struct LimitedAllocator { std::size_t remaining; };
static PageRecord *limitedAllocate(void *context) {
    auto *state = static_cast<LimitedAllocator *>(context);
    if (state->remaining == 0) return nullptr;
    --state->remaining;
    return static_cast<PageRecord *>(std::malloc(sizeof(PageRecord)));
}
static void testFragmentedPagePool() {
    LimitedAllocator allocator{3};
    TargetPages pages{};
    assert(initializePageTable(pages, limitedAllocate, testFree, &allocator));
    assert(pages.capacity == 3); // Partial preallocation is usable and bounded.
    std::uint8_t before[kPageSize]{}, after[kPageSize]{};
    after[0] = 1;
    assert(recordPatchedPage(pages, 0, before, after));
    assert(recordPatchedPage(pages, kPageSize, before, after));
    assert(recordPatchedPage(pages, 2 * kPageSize, before, after));
    assert(!recordPatchedPage(pages, 3 * kPageSize, before, after));
    assert(pages.count == 3 && pages.overflowCount == 1);
    destroyPageTable(pages);
}


static void testPageCaptureRevalidation() {
    TargetState target{};
    assert(initializePageTable(target.pages, testAllocate, testFree, nullptr));
    std::uint8_t page[kPageSize]{}, scratch[kPageSize]{};
    std::memset(page, 0x31, sizeof page);
    auto first = preparePageValidation(target, 0xabc, 4, 0x2000, page, sizeof page, scratch, sizeof scratch);
    assert(first.status == PageCaptureStatus::IdentityChanged && !first.restoredForCodeSignature);
    assert(std::memcmp(scratch, page, sizeof page) == 0);
    page[0x123] = 0x42; // Simulate BlueToolFixup patching after its original validator.
    assert(finishPageValidation(target, 0x2000, scratch, page, sizeof page));
    assert(target.pages.count == 1);

    auto again = preparePageValidation(target, 0xabc, 4, 0x2000, page, sizeof page, scratch, sizeof scratch);
    assert(again.status == PageCaptureStatus::Ready && again.restoredForCodeSignature);
    assert(page[0x123] == 0x31 && scratch[0x123] == 0x31);
    page[0x123] = 0x42; // Downstream BlueToolFixup patch runs again.
    assert(finishPageValidation(target, 0x2000, scratch, page, sizeof page));

    auto changedVnode = preparePageValidation(target, 0xabd, 5, 0x2000, page, sizeof page, scratch, sizeof scratch);
    assert(changedVnode.status == PageCaptureStatus::IdentityChanged);
    assert(target.pages.count == 0); // Records from the previous vnode are discarded.
    destroyPageTable(target.pages);
}

static void testDiagnosticsSaturation() {
    Diagnostics d{};
    d.apfsVerifyHook = HookStatus::Installed;
    d.apfsVerifyCalls = UINT64_MAX - 1;
    incrementSaturated(d.apfsVerifyCalls);
    incrementSaturated(d.apfsVerifyCalls);
    assert(d.apfsVerifyHook == HookStatus::Installed);
    assert(d.apfsVerifyCalls == UINT64_MAX);
}


static void testHookRoutingPolicy() {
    assert(decideApfsVerifyRoute(ExistingRoute::None, SymbolAvailability::EarlyAddressOnly) == RouteDecision::RouteByEarlyAddress);
    assert(decideApfsVerifyRoute(ExistingRoute::Long, SymbolAvailability::EarlyAddressOnly) == RouteDecision::RouteByEarlyAddress);
    assert(decideApfsVerifyRoute(ExistingRoute::Medium, SymbolAvailability::EarlyAddressOnly) == RouteDecision::RouteByEarlyAddress);
    assert(decideApfsVerifyRoute(ExistingRoute::Medium, SymbolAvailability::SymbolsRetained) == RouteDecision::RouteBySymbolWithLongMultiRoute);
    assert(decideApfsVerifyRoute(ExistingRoute::Short, SymbolAvailability::SymbolsRetained) == RouteDecision::RefuseShortRoute);
    assert(decideApfsVerifyRoute(ExistingRoute::Unknown, SymbolAvailability::EarlyAddressOnly) == RouteDecision::RefuseUnknownRoute);
    assert(!isRouteChainable(ExistingRoute::Unknown));
    assert(decideApfsVerifyRoute(ExistingRoute::Unknown, SymbolAvailability::SymbolsRetained) == RouteDecision::RefuseUnknownRoute);
}

int main() {
    testRecordAndRestore();
    testTwoPagesAndPartialMismatch();
    testOverflowAndCapacity();
    testUnrecordedAccounting();
    testIdentityIsolation();
    testPageOverlapIsAllOrNothing();
    testStateTargetSelection();
    testVerificationCopyAdapter();
    testDiagnosticsSaturation();
    testHookRoutingPolicy();
    testFragmentedPagePool();
    testPageCaptureRevalidation();
    std::cout << "APFSVerifyPages: all tests passed\n";
}
