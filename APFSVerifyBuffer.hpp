// BlueToolFixupAPFSVerifyFixup: APFS verification-buffer copy adapter.
// Kernel integration supplies allocation and invokes this only on a private copy.
#pragma once
#include "APFSVerifyPages.hpp"

namespace APFSVerify {

enum class BufferPreparation : uint8_t {
    InvalidArgument,
    NoMatchingPatch,
    CopyPrepared
};

struct BufferPreparationResult {
    BufferPreparation status{BufferPreparation::InvalidArgument};
    size_t restoredPageOverlaps{};
};

// Prepares a caller-owned scratch buffer. It never allocates and never mutates
// source. The caller must allocate scratchSize bytes before calling this helper.
// On InvalidArgument, scratch is not guaranteed to contain a usable copy.
inline BufferPreparationResult prepareVerificationCopy(
    const TargetPages &pages,
    uint64_t fileOffset,
    const uint8_t *source,
    size_t sourceSize,
    uint8_t *scratch,
    size_t scratchSize) {
    if (!source || !scratch || sourceSize == 0 || scratchSize < sourceSize)
        return {BufferPreparation::InvalidArgument, 0};

    memcpy(scratch, source, sourceSize);
    if (!holdsPatchedBytes(pages, fileOffset, source, sourceSize))
        return {BufferPreparation::NoMatchingPatch, 0};
    const size_t restored = restoreOriginalBytes(pages, fileOffset, scratch, sourceSize);
    if (restored == 0)
        return {BufferPreparation::NoMatchingPatch, 0};
    return {BufferPreparation::CopyPrepared, restored};
}

} // namespace APFSVerify
