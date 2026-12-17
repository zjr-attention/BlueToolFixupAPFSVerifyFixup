// Host-testable state transitions for the _cs_validate_page wrapper.
// Caller must hold the per-state lock across prepare -> original validator -> finish.
#pragma once
#include "APFSVerifyPages.hpp"

namespace APFSVerify {

enum class PageCaptureStatus : uint8_t {
    Ready,
    InvalidArgument,
    IdentityChanged,
    UnexpectedPageContents
};

struct PageCaptureResult {
    PageCaptureStatus status{PageCaptureStatus::InvalidArgument};
    bool restoredForCodeSignature{};
};

// Restores a previously patched page before code-signature revalidation, then
// snapshots the bytes that the original validator and downstream patch hooks
// will receive. scratch must be PAGE_SIZE bytes and is preallocated by caller.
inline PageCaptureResult preparePageValidation(TargetState &target,
                                               uintptr_t vnodeToken,
                                               uint32_t vnodeGeneration,
                                               uint64_t pageOffset,
                                               uint8_t *pageData,
                                               size_t pageDataSize,
                                               uint8_t *scratch,
                                               size_t scratchSize) {
    if (!pageData || !scratch || pageDataSize < kPageSize || scratchSize < kPageSize ||
        (pageOffset % kPageSize) != 0 || vnodeToken == 0)
        return {PageCaptureStatus::InvalidArgument, false};

    const bool changed = bindIdentity(target, vnodeToken, vnodeGeneration);
    bool restored = false;
    if (!changed) {
        for (size_t i = 0; i < target.pages.count; ++i) {
            const PageRecord &record = *target.pages.records[i];
            if (!record.valid || record.fileOffset != pageOffset || !pageHasPatch(record))
                continue;
            if (memcmp(pageData, record.patched, kPageSize) == 0) {
                memcpy(pageData, record.original, kPageSize);
                restored = true;
            } else if (memcmp(pageData, record.original, kPageSize) != 0) {
                // A third-party patch or a changed binary page is present. Do
                // not promote unknown bytes to the new "original" snapshot.
                removePageRecord(target.pages, pageOffset);
                memcpy(scratch, pageData, kPageSize);
                return {PageCaptureStatus::UnexpectedPageContents, false};
            }
            break;
        }
    }
    memcpy(scratch, pageData, kPageSize);
    return {changed ? PageCaptureStatus::IdentityChanged : PageCaptureStatus::Ready, restored};
}

// Call only after the downstream validator/patch chain returns. Records the
// final bytes, including BlueToolFixup's changes when this wrapper is outermost.
inline bool finishPageValidation(TargetState &target, uint64_t pageOffset,
                                 const uint8_t *scratchBefore,
                                 const uint8_t *pageAfter,
                                 size_t pageSize) {
    if (!scratchBefore || !pageAfter || pageSize < kPageSize)
        return false;
    return recordPatchedPage(target.pages, pageOffset, scratchBefore, pageAfter);
}

} // namespace APFSVerify
