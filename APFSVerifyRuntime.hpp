// Host-testable orchestration shared by the XNU adapter and unit tests.
// All callbacks are supplied by the adapter; no XNU symbols are referenced here.
#pragma once
#include "APFSVerifyBuffer.hpp"
#include "APFSVerifyDiagnostics.hpp"
#include "APFSVerifyPageCapture.hpp"

namespace APFSVerify {

// Bound the temporary kernel allocation made by the APFS verify hook. A larger
// verification request is passed through unchanged; it is never truncated.
constexpr size_t kMaxVerifyBufferSize = 1u << 20; // 1 MiB

// XNU vnode_verify_flags_t values. Only file-data buffers may be rewritten:
// DEFAULT (0) and WITH_CONTEXT (2) on every supported kernel; the Sequoia XNU
// mapped-data fallback additionally uses WITH_CONTEXT|CONTEXT_FREE (6).
// CONTEXT_ALLOC (1), standalone CONTEXT_FREE (4), and unknown bits/combinations
// are passed through unchanged.
constexpr int32_t kVnodeVerifyContextAlloc = 1;
constexpr int32_t kVnodeVerifyWithContext = 2;
constexpr int32_t kVnodeVerifyContextFree = 4;

inline bool supportsFileDataVerificationFlags(int32_t flags) {
    if ((flags & kVnodeVerifyContextAlloc) != 0)
        return false;
    return flags == 0 || flags == kVnodeVerifyWithContext ||
           flags == (kVnodeVerifyWithContext | kVnodeVerifyContextFree);
}

// 按内核版本分支的 flags 白名单(参照 BTLEAdvFixup 按版本分发的方式)。
// flags 6 (WITH_CONTEXT|CONTEXT_FREE) 来自 Sequoia XNU vfs_cluster.c 的
// mapped-data 回退路径;Sonoma/Tahoe 未做对应的 XNU 行验证,只放行
// 0 与 2,其余组合透传给原始 verifier(fail-open,不保证修复成功)。
inline bool supportsFileDataVerificationFlagsForKernel(int32_t flags, uint32_t kernelMajor) {
    if (kernelMajor >= 24) // Sequoia (Darwin 24) 及更新
        return supportsFileDataVerificationFlags(flags);
    return flags == 0 || flags == kVnodeVerifyWithContext;
}

struct RuntimeOps {
    void *context{};
    void (*lock)(void *context){};
    void (*unlock)(void *context){};
    uint8_t *(*allocateVerifyCopy)(void *context, size_t size){};
    void (*freeVerifyCopy)(void *context, uint8_t *buffer, size_t size){};
};

inline bool validLockOps(const RuntimeOps &ops) {
    return ops.lock && ops.unlock;
}

inline bool identityMatches(const TargetState &target, uintptr_t vnodeToken,
                            uint32_t vnodeGeneration) {
    return target.identity.valid && target.identity.vnodeToken == vnodeToken &&
           target.identity.vnodeGeneration == vnodeGeneration;
}

// Runs the code-signature validation chain while holding the same lock used by
// APFS verification. This mirrors the proven ordering: restore an old patch,
// let the complete downstream chain run (including BlueToolFixup), then record
// the final page. `originalValidator` must be a synchronous callable.
template <typename OriginalValidator>
inline PageCaptureResult runPageValidation(TargetState &target, const RuntimeOps &ops,
                                           uintptr_t vnodeToken,
                                           uint32_t vnodeGeneration,
                                           uint64_t pageOffset,
                                           uint8_t *pageData,
                                           size_t pageDataSize,
                                           uint8_t *scratch,
                                           size_t scratchSize,
                                           OriginalValidator originalValidator) {
    if (!validLockOps(ops)) {
        originalValidator();
        return {PageCaptureStatus::InvalidArgument, false};
    }
    ops.lock(ops.context);
    PageCaptureResult result = preparePageValidation(target, vnodeToken, vnodeGeneration,
        pageOffset, pageData, pageDataSize, scratch, scratchSize);
    if (result.status == PageCaptureStatus::InvalidArgument) {
        ops.unlock(ops.context);
        originalValidator();
        return result;
    }
    originalValidator();
    if (result.status != PageCaptureStatus::UnexpectedPageContents)
        finishPageValidation(target, pageOffset, scratch, pageData, pageDataSize);
    ops.unlock(ops.context);
    return result;
}

// APFS verification path. The target is selected by the vnode identity already
// captured by _cs_validate_page. Allocation occurs outside the page lock; the
// identity and patch match are rechecked after allocation to close the race.
// On any uncertainty or allocation failure, the original verifier receives
// the untouched arguments and decides the result.
//
// The file-data flags allow-list is selected by the running kernel's XNU line
// (see supportsFileDataVerificationFlagsForKernel): Sequoia+ accepts the
// mapped-data 6 path, older kernels only 0/2. VerifyArgs is a template so the
// per-version argument layouts in APFSVerifyArgs.hpp share this orchestration.
template <typename VerifyArgs, typename OriginalVerifier>
inline int runApfsVerify(State &state, const RuntimeOps &ops,
                         uintptr_t vnodeToken, uint32_t vnodeGeneration,
                         VerifyArgs *args, Diagnostics *diagnostics,
                         bool flagsSupported,
                         OriginalVerifier originalVerifier) {
    if (diagnostics) incrementSaturatedAtomic(diagnostics->apfsVerifyCalls);
    // `buf` is file data only for the flags the running kernel's XNU line is
    // known to pass a real data buffer with. Context allocation and unknown
    // combinations pass through unchanged.
    if (!args || !args->buf || args->bufsize == 0 ||
        args->bufsize > kMaxVerifyBufferSize || args->foffset < 0 ||
        !flagsSupported || !validLockOps(ops) ||
        !ops.allocateVerifyCopy || !ops.freeVerifyCopy) {
        if (diagnostics) incrementSaturatedAtomic(diagnostics->apfsVerifyOriginalFallbacks);
        return originalVerifier(args);
    }

    TargetState *candidate = nullptr;
    size_t candidateIndex = SIZE_MAX;
    bool generationMismatch = false;
    ops.lock(ops.context);
    for (size_t index = 0; index < 2; ++index) {
        TargetState &target = state.targets[index];
        if (target.identity.valid && target.identity.vnodeToken == vnodeToken &&
            target.identity.vnodeGeneration != vnodeGeneration)
            generationMismatch = true;
        if (identityMatches(target, vnodeToken, vnodeGeneration) &&
            holdsPatchedBytes(target.pages, static_cast<uint64_t>(args->foffset),
                              args->buf, args->bufsize)) {
            candidate = &target;
            candidateIndex = index;
            break;
        }
    }
    ops.unlock(ops.context);
    if (generationMismatch && diagnostics)
        incrementSaturatedAtomic(diagnostics->apfsVerifyIdentityMismatches);
    if (!candidate) {
        if (diagnostics) incrementSaturatedAtomic(diagnostics->apfsVerifyOriginalFallbacks);
        return originalVerifier(args);
    }

    uint8_t *copy = ops.allocateVerifyCopy(ops.context, args->bufsize);
    if (!copy) {
        if (diagnostics) {
            incrementSaturatedAtomic(diagnostics->apfsVerifyAllocationFailures);
            incrementSaturatedAtomic(diagnostics->apfsVerifyOriginalFallbacks);
        }
        return originalVerifier(args);
    }

    BufferPreparationResult prepared{};
    bool identityChangedDuringAllocation = false;
    ops.lock(ops.context);
    if (identityMatches(*candidate, vnodeToken, vnodeGeneration)) {
        prepared = prepareVerificationCopy(candidate->pages,
            static_cast<uint64_t>(args->foffset), args->buf, args->bufsize,
            copy, args->bufsize);
    } else {
        identityChangedDuringAllocation = true;
    }
    ops.unlock(ops.context);
    if (identityChangedDuringAllocation && diagnostics)
        incrementSaturatedAtomic(diagnostics->apfsVerifyIdentityMismatches);

    if (prepared.status != BufferPreparation::CopyPrepared) {
        ops.freeVerifyCopy(ops.context, copy, args->bufsize);
        if (diagnostics) incrementSaturatedAtomic(diagnostics->apfsVerifyOriginalFallbacks);
        return originalVerifier(args);
    }

    VerifyArgs copied = *args;
    copied.buf = copy;
    if (diagnostics) {
        incrementSaturatedAtomic(diagnostics->apfsVerifyCopyPreparations);
        incrementSaturatedAtomic(diagnostics->apfsVerifyRestoredPageOverlaps,
                                 prepared.restoredPageOverlaps);
        if (candidateIndex == targetIndex(Target::BluetoothD))
            incrementSaturatedAtomic(diagnostics->bluetoothDVerifyOverlaps,
                                     prepared.restoredPageOverlaps);
        else if (candidateIndex == targetIndex(Target::BlueTool))
            incrementSaturatedAtomic(diagnostics->blueToolVerifyOverlaps,
                                     prepared.restoredPageOverlaps);
    }
    const int result = originalVerifier(&copied);
    if (diagnostics) {
        if (result == 0) {
            incrementSaturatedAtomic(diagnostics->apfsVerifyCopySuccesses);
            if (candidateIndex == targetIndex(Target::BluetoothD))
                incrementSaturatedAtomic(diagnostics->bluetoothDVerifyCopySuccesses);
            else if (candidateIndex == targetIndex(Target::BlueTool))
                incrementSaturatedAtomic(diagnostics->blueToolVerifyCopySuccesses);
        } else {
            incrementSaturatedAtomic(diagnostics->apfsVerifyCopyFailures);
        }
    }
    ops.freeVerifyCopy(ops.context, copy, args->bufsize);
    return result;
}

} // namespace APFSVerify
