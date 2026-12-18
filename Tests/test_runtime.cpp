#include "../APFSVerifyRuntime.hpp"
#include <cassert>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iostream>

using namespace APFSVerify;

struct TestPageTable {
    TargetPages pages{};
    TestPageTable() { assert(initializePageTable(pages, allocRecord, freeRecord, nullptr)); }
    ~TestPageTable() { destroyPageTable(pages); }
    static PageRecord *allocRecord(void *) { return static_cast<PageRecord *>(std::malloc(sizeof(PageRecord))); }
    static void freeRecord(void *, PageRecord *p) { std::free(p); }
};

struct TestOps {
    unsigned lockDepth{};
    unsigned lockCalls{};
    unsigned unlockCalls{};
    bool failAllocation{};
    unsigned allocationCalls{};
    TargetState *mutateTarget{};
    bool mutateIdentityOnAllocation{};
};
static void lockFn(void *p) { auto *s = static_cast<TestOps *>(p); ++s->lockDepth; ++s->lockCalls; }
static void unlockFn(void *p) { auto *s = static_cast<TestOps *>(p); assert(s->lockDepth == 1); --s->lockDepth; ++s->unlockCalls; }
static std::uint8_t *allocCopy(void *p, std::size_t n) {
    auto *s = static_cast<TestOps *>(p);
    ++s->allocationCalls;
    if (s->mutateIdentityOnAllocation && s->mutateTarget) {
        s->mutateIdentityOnAllocation = false;
        bindIdentity(*s->mutateTarget, 0x999, 99);
    }
    return s->failAllocation ? nullptr : static_cast<std::uint8_t *>(std::malloc(n));
}
static void freeCopy(void *, std::uint8_t *p, std::size_t) { std::free(p); }

struct VerifyArgs {
    void *desc{};
    void *vp{};
    std::int64_t foffset{};
    std::uint8_t *buf{};
    std::size_t bufsize{};
    std::size_t *verifyBlockSize{};
    void **verifyContext{};
    std::int32_t flags{};
    void *context{};
};

static void testDualTargetVerifyAndAllocationFallback() {
    TestPageTable btld, blue;
    State state{};
    state.targets[0].pages = btld.pages;
    state.targets[1].pages = blue.pages;
    // Avoid double-free: state uses the same test-owned backing stores.
    state.targets[0].pages.deallocate = nullptr;
    state.targets[1].pages.deallocate = nullptr;
    assert(bindIdentity(state.targets[0], 0x100, 7));
    assert(bindIdentity(state.targets[1], 0x200, 9));

    std::uint8_t original[kPageSize]{}, patched[kPageSize]{};
    std::memset(original, 0x31, sizeof original);
    std::memcpy(patched, original, sizeof patched);
    patched[100] = 0x42;
    assert(recordPatchedPage(state.targets[0].pages, 0x4000, original, patched));

    TestOps context{};
    RuntimeOps ops{&context, lockFn, unlockFn, allocCopy, freeCopy};
    Diagnostics diag{};
    VerifyArgs args{};
    args.vp = reinterpret_cast<void *>(0x100);
    args.foffset = 0x4000;
    args.buf = patched;
    args.bufsize = sizeof patched;
    void *verifyContextValue = nullptr;
    args.verifyContext = &verifyContextValue;
    // The XNU WITH_CONTEXT contract requires a non-null verify-context slot.
    args.flags = kVnodeVerifyWithContext;
    bool sawPrivateCopy = false;
    const int result = runApfsVerify(state, ops, 0x100, 7, &args, &diag, true,
        [&](VerifyArgs *seen) {
            sawPrivateCopy = seen != &args && seen->buf != args.buf &&
                seen->flags == args.flags &&
                std::memcmp(seen->buf, original, sizeof original) == 0;
            return 0;
        });
    assert(result == 0 && sawPrivateCopy);
    assert(std::memcmp(patched, original, sizeof patched) != 0);
    assert(diag.apfsVerifyCalls == 1 && diag.apfsVerifyCopyPreparations == 1);
    assert(diag.apfsVerifyRestoredPageOverlaps == 1);
    assert(diag.apfsVerifyCopySuccesses == 1 && diag.apfsVerifyCopyFailures == 0);
    assert(diag.bluetoothDVerifyOverlaps == 1 && diag.bluetoothDVerifyCopySuccesses == 1);
    assert(diag.blueToolVerifyOverlaps == 0 && diag.blueToolVerifyCopySuccesses == 0);
    assert(context.lockDepth == 0 && context.lockCalls == context.unlockCalls);

    // The second target has independent page records and per-target rescue counters.
    std::uint8_t blueOriginal[kPageSize]{}, bluePatched[kPageSize]{};
    std::memset(blueOriginal, 0x51, sizeof blueOriginal);
    std::memcpy(bluePatched, blueOriginal, sizeof bluePatched);
    bluePatched[201] = 0x52;
    assert(recordPatchedPage(state.targets[1].pages, 0x8000, blueOriginal, bluePatched));
    VerifyArgs blueArgs = args;
    blueArgs.vp = reinterpret_cast<void *>(0x200);
    blueArgs.foffset = 0x8000;
    blueArgs.buf = bluePatched;
    bool blueToolPrivateCopy = false;
    runApfsVerify(state, ops, 0x200, 9, &blueArgs, &diag, true,
        [&](VerifyArgs *seen) {
            blueToolPrivateCopy = seen != &blueArgs &&
                std::memcmp(seen->buf, blueOriginal, sizeof blueOriginal) == 0;
            return 0;
        });
    assert(blueToolPrivateCopy);
    assert(diag.blueToolVerifyOverlaps == 1 && diag.blueToolVerifyCopySuccesses == 1);

    // DEFAULT (0) is also a file-data verification request and must use a
    // private buffer when the tracked patch bytes are present.
    VerifyArgs defaultFlags = args;
    defaultFlags.flags = 0;
    bool defaultFlagsUsedPrivateCopy = false;
    const unsigned allocationsBeforeDefault = context.allocationCalls;
    runApfsVerify(state, ops, 0x100, 7, &defaultFlags, &diag, true,
        [&](VerifyArgs *seen) {
            defaultFlagsUsedPrivateCopy = seen != &defaultFlags &&
                seen->buf != defaultFlags.buf && seen->flags == 0 &&
                std::memcmp(seen->buf, original, sizeof original) == 0;
            return 12;
        });
    assert(defaultFlagsUsedPrivateCopy);
    assert(context.allocationCalls == allocationsBeforeDefault + 1);
    assert(diag.apfsVerifyCopyFailures == 1); // Original verifier returned 12.

    // Oversized requests must be passed through without an unbounded IOMalloc.
    const unsigned allocationsBeforeOversize = context.allocationCalls;
    VerifyArgs oversized = args;
    oversized.bufsize = kMaxVerifyBufferSize + 1;
    bool oversizedUsedOriginal = false;
    runApfsVerify(state, ops, 0x100, 7, &oversized, &diag, true,
        [&](VerifyArgs *seen) { oversizedUsedOriginal = seen == &oversized; return 7; });
    assert(oversizedUsedOriginal);
    assert(context.allocationCalls == allocationsBeforeOversize);

    // XNU's data-verification fallback can combine WITH_CONTEXT (2) and
    // CONTEXT_FREE (4). This is still file data and must receive the private copy.
    VerifyArgs contextFreeData = args;
    contextFreeData.flags = kVnodeVerifyWithContext | kVnodeVerifyContextFree;
    bool contextFreeUsedPrivateCopy = false;
    runApfsVerify(state, ops, 0x100, 7, &contextFreeData, &diag, true,
        [&](VerifyArgs *seen) {
            contextFreeUsedPrivateCopy = seen != &contextFreeData &&
                seen->buf != contextFreeData.buf &&
                seen->verifyContext == contextFreeData.verifyContext &&
                seen->flags == contextFreeData.flags &&
                std::memcmp(seen->buf, original, sizeof original) == 0;
            return 9;
        });
    assert(contextFreeUsedPrivateCopy);
    assert(context.allocationCalls == allocationsBeforeOversize + 1);
    assert(diag.apfsVerifyCopyFailures == 2); // Original verifier returned 9.

    // Standalone CONTEXT_FREE does not provide file data and must pass through.
    // flagsSupported mirrors the adapter's per-kernel policy for flags 4.
    VerifyArgs contextFreeOnly = args;
    contextFreeOnly.flags = kVnodeVerifyContextFree;
    bool contextFreeUsedOriginal = false;
    const unsigned allocationsBeforeUnsupported = context.allocationCalls;
    runApfsVerify(state, ops, 0x100, 7, &contextFreeOnly, &diag,
        supportsFileDataVerificationFlagsForKernel(contextFreeOnly.flags, 24),
        [&](VerifyArgs *seen) { contextFreeUsedOriginal = seen == &contextFreeOnly; return 8; });
    assert(contextFreeUsedOriginal);
    assert(context.allocationCalls == allocationsBeforeUnsupported);

    // Context allocation is not a file-data verification buffer operation.
    VerifyArgs contextAlloc = args;
    contextAlloc.flags = kVnodeVerifyContextAlloc;
    bool contextAllocUsedOriginal = false;
    runApfsVerify(state, ops, 0x100, 7, &contextAlloc, &diag,
        supportsFileDataVerificationFlagsForKernel(contextAlloc.flags, 24),
        [&](VerifyArgs *seen) { contextAllocUsedOriginal = seen == &contextAlloc; return 10; });
    assert(contextAllocUsedOriginal);
    assert(context.allocationCalls == allocationsBeforeUnsupported);

    // Unknown bits/combinations fail closed rather than being treated as bytes.
    VerifyArgs unknownFlags = args;
    unknownFlags.flags = 10;
    bool unknownUsedOriginal = false;
    runApfsVerify(state, ops, 0x100, 7, &unknownFlags, &diag,
        supportsFileDataVerificationFlagsForKernel(unknownFlags.flags, 24),
        [&](VerifyArgs *seen) { unknownUsedOriginal = seen == &unknownFlags; return 11; });
    assert(unknownUsedOriginal);
    assert(context.allocationCalls == allocationsBeforeUnsupported);

    context.failAllocation = true;
    bool usedOriginal = false;
    runApfsVerify(state, ops, 0x100, 7, &args, &diag, true,
        [&](VerifyArgs *seen) { usedOriginal = seen == &args; return 5; });
    assert(usedOriginal && diag.apfsVerifyAllocationFailures == 1);
    assert(diag.apfsVerifyOriginalFallbacks > 0);

    // Same vnode address with a different generation is not a match.
    bool mismatchOriginal = false;
    runApfsVerify(state, ops, 0x100, 8, &args, &diag, true,
        [&](VerifyArgs *seen) { mismatchOriginal = seen == &args; return 6; });
    assert(mismatchOriginal && diag.apfsVerifyIdentityMismatches == 1);
}

static void testIdentityRaceDuringVerifyCopyAllocation() {
    TestPageTable pool;
    State state{};
    state.targets[0].pages = pool.pages;
    state.targets[0].pages.deallocate = nullptr;
    assert(bindIdentity(state.targets[0], 0x100, 7));
    std::uint8_t original[kPageSize]{}, patched[kPageSize]{};
    std::memset(original, 0x61, sizeof original);
    std::memcpy(patched, original, sizeof patched);
    patched[19] = 0x62;
    assert(recordPatchedPage(state.targets[0].pages, 0x9000, original, patched));

    TestOps context{};
    context.mutateTarget = &state.targets[0];
    context.mutateIdentityOnAllocation = true;
    RuntimeOps ops{&context, lockFn, unlockFn, allocCopy, freeCopy};
    Diagnostics diagnostics{};
    VerifyArgs args{};
    args.vp = reinterpret_cast<void *>(0x100);
    args.foffset = 0x9000;
    args.buf = patched;
    args.bufsize = sizeof patched;
    bool originalArgsUsed = false;
    runApfsVerify(state, ops, 0x100, 7, &args, &diagnostics, true,
        [&](VerifyArgs *seen) { originalArgsUsed = seen == &args; return 0; });
    assert(originalArgsUsed);
    assert(diagnostics.apfsVerifyIdentityMismatches == 1);
    assert(diagnostics.apfsVerifyCopyPreparations == 0);
    assert(context.lockDepth == 0 && context.lockCalls == context.unlockCalls);
}

// Sonoma→Tahoe 都放行 mapped-data 的 flags 6;CONTEXT_ALLOC、单独
// CONTEXT_FREE、Tahoe PRECOMPUTED(8/10)及其他组合必须透传。
static void testKernelVersionFlagPolicy() {
    assert(supportsFileDataVerificationFlagsForKernel(0, 23));
    assert(supportsFileDataVerificationFlagsForKernel(kVnodeVerifyWithContext, 23));
    assert(supportsFileDataVerificationFlagsForKernel(
        kVnodeVerifyWithContext | kVnodeVerifyContextFree, 23));
    assert(!supportsFileDataVerificationFlagsForKernel(kVnodeVerifyContextAlloc, 23));
    assert(!supportsFileDataVerificationFlagsForKernel(4, 23));
    assert(!supportsFileDataVerificationFlagsForKernel(10, 23));

    assert(supportsFileDataVerificationFlagsForKernel(0, 24));
    assert(supportsFileDataVerificationFlagsForKernel(kVnodeVerifyWithContext, 24));
    assert(supportsFileDataVerificationFlagsForKernel(
        kVnodeVerifyWithContext | kVnodeVerifyContextFree, 24));
    assert(!supportsFileDataVerificationFlagsForKernel(kVnodeVerifyContextAlloc, 24));
    assert(!supportsFileDataVerificationFlagsForKernel(4, 24));
    assert(!supportsFileDataVerificationFlagsForKernel(10, 24));

    // Tahoe (Darwin 25) 与 Sonoma/Sequoia 使用同一文件数据白名单。
    assert(supportsFileDataVerificationFlagsForKernel(
        kVnodeVerifyWithContext | kVnodeVerifyContextFree, 25));
    assert(!supportsFileDataVerificationFlagsForKernel(8, 25));
    assert(!supportsFileDataVerificationFlagsForKernel(10, 25));

    // PRECOMPUTED 即使页面记录匹配也必须透传:其缓冲区不是原始文件数据。
    TestPageTable pool;
    State state{};
    state.targets[0].pages = pool.pages;
    state.targets[0].pages.deallocate = nullptr;
    assert(bindIdentity(state.targets[0], 0x300, 5));
    std::uint8_t original[kPageSize]{}, patched[kPageSize]{};
    std::memset(original, 0x71, sizeof original);
    std::memcpy(patched, original, sizeof patched);
    patched[7] = 0x72;
    assert(recordPatchedPage(state.targets[0].pages, 0xA000, original, patched));
    TestOps context{};
    RuntimeOps ops{&context, lockFn, unlockFn, allocCopy, freeCopy};
    Diagnostics diag{};
    VerifyArgs args{};
    args.vp = reinterpret_cast<void *>(0x300);
    args.foffset = 0xA000;
    args.buf = patched;
    args.bufsize = sizeof patched;
    args.flags = 8;
    bool usedOriginal = false;
    const unsigned allocationsBefore = context.allocationCalls;
    const int result = runApfsVerify(state, ops, 0x300, 5, &args, &diag,
        supportsFileDataVerificationFlagsForKernel(args.flags, 25),
        [&](VerifyArgs *seen) { usedOriginal = seen == &args; return 3; });
    assert(result == 3 && usedOriginal);
    assert(context.allocationCalls == allocationsBefore);
    assert(diag.apfsVerifyOriginalFallbacks == 1);
}

static void testUnexpectedPageContentsAreNotPromoted() {
    TargetState target{};
    TestPageTable pool;
    target.pages = pool.pages;
    target.pages.deallocate = nullptr;
    assert(bindIdentity(target, 0xabc, 3));
    std::uint8_t original[kPageSize]{}, patched[kPageSize]{}, scratch[kPageSize]{};
    std::memset(original, 0x11, sizeof original);
    std::memcpy(patched, original, sizeof patched);
    patched[10] = 0x22;
    assert(recordPatchedPage(target.pages, 0x1000, original, patched));
    patched[11] = 0x33; // Simulate a third-party change not present in our snapshot.
    TestOps context{};
    RuntimeOps ops{&context, lockFn, unlockFn, allocCopy, freeCopy};
    auto capture = runPageValidation(target, ops, 0xabc, 3, 0x1000,
        patched, sizeof patched, scratch, sizeof scratch, [&]() {
            patched[12] = 0x44; // Downstream chain still runs, but its bytes are not trusted.
        });
    assert(capture.status == PageCaptureStatus::UnexpectedPageContents);
    assert(target.pages.count == 0);
}

static void testPageValidationHoldsLockAcrossChain() {
    TargetState target{};
    TestPageTable pool;
    target.pages = pool.pages;
    target.pages.deallocate = nullptr;
    std::uint8_t page[kPageSize]{}, scratch[kPageSize]{};
    TestOps context{};
    RuntimeOps ops{&context, lockFn, unlockFn, allocCopy, freeCopy};
    auto result = runPageValidation(target, ops, 0x777, 1, 0x2000,
        page, sizeof page, scratch, sizeof scratch, [&]() {
            assert(context.lockDepth == 1);
            page[0x80] = 0x91; // Simulate the downstream BlueToolFixup patch.
        });
    assert(result.status == PageCaptureStatus::IdentityChanged);
    assert(context.lockDepth == 0 && context.lockCalls == 1 && context.unlockCalls == 1);
    assert(target.pages.count == 1);
}

// Full-capacity target: every subsequent distinct patched page is unrecordable.
// The runtime-level check that holdsPatchedBytes/restore still behave safely
// with a full table and that the overflow gauge keeps counting past capacity.
static void testFullTableRemainsSafe() {
    TargetState target{};
    TestPageTable pool;
    target.pages = pool.pages;
    target.pages.deallocate = nullptr;
    assert(bindIdentity(target, 0x500, 2));
    std::uint8_t original[kPageSize]{}, patched[kPageSize]{};
    std::memset(original, 0x81, sizeof original);
    std::memcpy(patched, original, sizeof patched);
    for (std::size_t i = 0; i < kMaxPatchedPagesPerTarget; ++i) {
        patched[3 + i] = static_cast<std::uint8_t>(0x90 + i);
        assert(recordPatchedPage(target.pages, i * kPageSize, original, patched));
    }
    assert(target.pages.count == kMaxPatchedPagesPerTarget);
    // One more distinct page cannot be recorded and must only bump the gauge.
    assert(!recordPatchedPage(target.pages, kMaxPatchedPagesPerTarget * kPageSize, original, patched));
    assert(target.pages.count == kMaxPatchedPagesPerTarget);
    assert(target.pages.overflowCount == 1);
    // A tracked page near capacity still restores normally through a copy.
    std::uint8_t block[kPageSize];
    std::memcpy(block, patched, sizeof block);
    assert(holdsPatchedBytes(target.pages, (kMaxPatchedPagesPerTarget - 1) * kPageSize, block, sizeof block));
    assert(restoreOriginalBytes(target.pages, (kMaxPatchedPagesPerTarget - 1) * kPageSize, block, sizeof block) == 1);
    assert(std::memcmp(block, original, sizeof block) == 0);
}

int main() {
    testDualTargetVerifyAndAllocationFallback();
    testIdentityRaceDuringVerifyCopyAllocation();
    testUnexpectedPageContentsAreNotPromoted();
    testPageValidationHoldsLockAcrossChain();
    testKernelVersionFlagPolicy();
    testFullTableRemainsSafe();
    std::cout << "APFSVerifyRuntime: all tests passed\n";
}
