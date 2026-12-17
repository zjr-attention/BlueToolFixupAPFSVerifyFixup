// BlueToolFixupAPFSVerifyFixup: host-testable page bookkeeping primitives.
// No IOKit/XNU types. Caller must serialize access to each TargetPages instance.
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <string.h>

namespace APFSVerify {

#if defined(PAGE_SIZE)
constexpr size_t kPageSize = PAGE_SIZE;
#else
constexpr size_t kPageSize = 4096;
#endif
static_assert(kPageSize == 4096, "BlueToolFixupAPFSVerifyFixup currently supports 4 KiB x86_64 pages only");
constexpr size_t kMaxPatchedPagesPerTarget = 32;

enum class Target : uint8_t { BluetoothD = 0, BlueTool = 1 };

constexpr size_t targetIndex(Target target) {
    return static_cast<size_t>(target);
}

struct PageRecord {
    uint64_t fileOffset{};
    uint8_t original[kPageSize];
    uint8_t patched[kPageSize];
    bool valid;
};

using AllocatePageRecord = PageRecord *(*)(void *context);
using FreePageRecord = void (*)(void *context, PageRecord *record);

// Each snapshot is allocated independently during plugin initialization. No
// allocation occurs in either validation hook, and no 256 KiB contiguous block
// is required for one target.
struct TargetPages {
    PageRecord *records[kMaxPatchedPagesPerTarget]{};
    size_t capacity{};
    size_t count{};
    uint32_t overflowCount{};
    AllocatePageRecord allocate{};
    FreePageRecord deallocate{};
    void *allocatorContext{};
};

// A tracked page that could not be recorded (the table is full) is counted
// instead of being silently ignored. This makes "an unprotectable patched
// page exists" observable through BlueToolFixupAPFSVerifyUnrecordedPages.
inline void notePageOverflow(TargetPages &pages) {
    if (pages.overflowCount != UINT32_MAX)
        ++pages.overflowCount;
}

// Cumulative "distinct patched pages that could never be recorded" accounting.
// The per-target overflow gauge is monotonic between identity re-binds, so the
// delta since the previous observation accumulates every unrecordable page
// without under-counting. A re-bound identity resets the gauge to zero; the
// cumulative value then tracks the new gauge instead of double-counting the
// pre-reset overflows. Shared by the kernel adapter and the host tests.
struct UnrecordedAccounting {
    uint64_t lastGauge{};
    uint64_t cumulative{};
};

inline void accountOverflowDelta(UnrecordedAccounting &accounting, uint64_t currentGauge) {
    if (currentGauge >= accounting.lastGauge)
        accounting.cumulative += currentGauge - accounting.lastGauge;
    else
        accounting.cumulative = currentGauge; // Gauge was reset by a re-bound identity.
    accounting.lastGauge = currentGauge;
}

inline bool initializePageTable(TargetPages &pages, AllocatePageRecord allocate,
                                FreePageRecord deallocate, void *context) {
    if (!allocate || !deallocate || pages.capacity != 0)
        return false;
    pages.allocate = allocate;
    pages.deallocate = deallocate;
    pages.allocatorContext = context;
    while (pages.capacity < kMaxPatchedPagesPerTarget) {
        PageRecord *record = allocate(context);
        if (!record)
            break;
        *record = PageRecord{};
        pages.records[pages.capacity++] = record;
    }
    if (pages.capacity == 0) {
        pages = TargetPages{};
        return false;
    }
    return true;
}

inline void clearPageTable(TargetPages &pages) {
    pages.count = 0;
    pages.overflowCount = 0;
}

inline void destroyPageTable(TargetPages &pages) {
    if (pages.deallocate) {
        for (size_t i = 0; i < pages.capacity; ++i)
            if (pages.records[i])
                pages.deallocate(pages.allocatorContext, pages.records[i]);
    }
    pages = TargetPages{};
}

struct FileIdentity {
    uintptr_t vnodeToken{}; // opaque identity only; kernel adapter supplies vnode_t value
    uint32_t vnodeGeneration{};
    bool valid{};
};

struct TargetState {
    FileIdentity identity{};
    TargetPages pages{};
};

struct State {
    TargetState targets[2]{};
};

inline TargetState *stateFor(State &state, Target target) {
    const size_t index = targetIndex(target);
    return index < 2 ? &state.targets[index] : nullptr;
}

inline const TargetState *stateFor(const State &state, Target target) {
    const size_t index = targetIndex(target);
    return index < 2 ? &state.targets[index] : nullptr;
}

struct Overlap {
    size_t bufferOffset{};
    size_t pageOffset{};
    size_t length{};
};

inline bool checkedEnd(uint64_t start, size_t length, uint64_t &end) {
    if (length == 0 || length > UINT64_MAX - start)
        return false;
    end = start + static_cast<uint64_t>(length);
    return true;
}

inline bool overlapOf(uint64_t pageOffset, uint64_t bufferOffset,
                      size_t bufferSize, Overlap &out) {
    if ((pageOffset % kPageSize) != 0 || bufferSize == 0)
        return false;
    uint64_t pageEnd = 0, bufferEnd = 0;
    if (!checkedEnd(pageOffset, kPageSize, pageEnd) ||
        !checkedEnd(bufferOffset, bufferSize, bufferEnd))
        return false;
    const uint64_t begin = pageOffset > bufferOffset ? pageOffset : bufferOffset;
    const uint64_t end = pageEnd < bufferEnd ? pageEnd : bufferEnd;
    if (begin >= end)
        return false;
    out.bufferOffset = static_cast<size_t>(begin - bufferOffset);
    out.pageOffset = static_cast<size_t>(begin - pageOffset);
    out.length = static_cast<size_t>(end - begin);
    return true;
}

// A changed page is recorded once per file offset. Re-observing a reloaded page replaces its snapshot.
// Returns true only when a changed page was stored.
inline bool removePageRecord(TargetPages &pages, uint64_t offset) {
    for (size_t i = 0; i < pages.count; ++i) {
        if (pages.records[i]->fileOffset != offset)
            continue;
        pages.records[i]->valid = false;
        if (i + 1 != pages.count) {
            PageRecord *last = pages.records[pages.count - 1];
            pages.records[pages.count - 1] = pages.records[i];
            pages.records[i] = last;
        }
        --pages.count;
        return true;
    }
    return false;
}

inline bool recordPatchedPage(TargetPages &pages, uint64_t offset,
                              const uint8_t *before, const uint8_t *after) {
    if (!before || !after || (offset % kPageSize) != 0)
        return false;
    if (memcmp(before, after, kPageSize) == 0) {
        removePageRecord(pages, offset);
        return false;
    }

    size_t index = 0;
    while (index < pages.count && pages.records[index]->fileOffset != offset)
        ++index;

    if (index == pages.count) {
        if (pages.count >= pages.capacity) {
            notePageOverflow(pages);
            return false;
        }
        ++pages.count;
    }

    PageRecord &record = *pages.records[index];
    record.fileOffset = offset;
    memcpy(record.original, before, kPageSize);
    memcpy(record.patched, after, kPageSize);
    record.valid = true;
    return true;
}

inline bool pageHasPatch(const PageRecord &record) {
    return record.valid && memcmp(record.original, record.patched, kPageSize) != 0;
}

// Returns true only when every byte changed by the patch inside this overlap
// still matches the recorded patched image. This is all-or-nothing per page
// overlap: a partially changed/newer page is never partially repaired.
inline bool overlapContainsPatch(const PageRecord &record, const Overlap &overlap) {
    if (!pageHasPatch(record) || overlap.length == 0)
        return false;
    for (size_t j = 0; j < overlap.length; ++j) {
        const size_t pageIndex = overlap.pageOffset + j;
        if (record.original[pageIndex] != record.patched[pageIndex])
            return true;
    }
    return false;
}

inline bool overlapMatchesPatch(const PageRecord &record, const Overlap &overlap,
                                const uint8_t *buffer) {
    if (!buffer || !overlapContainsPatch(record, overlap))
        return false;
    for (size_t j = 0; j < overlap.length; ++j) {
        const size_t pageIndex = overlap.pageOffset + j;
        if (record.original[pageIndex] != record.patched[pageIndex] &&
            buffer[overlap.bufferOffset + j] != record.patched[pageIndex])
            return false;
    }
    return true;
}

// Restores only an overlap whose complete set of modified bytes still matches
// the recorded patched image. The APFS caller must pass a private copy, never
// the live VM page or the original verification buffer.
inline size_t restoreOriginalBytes(const TargetPages &pages, uint64_t fileOffset,
                                        uint8_t *copy, size_t size) {
    if (!copy || size == 0)
        return 0;
    // Preflight the complete verification range before changing any byte.
    // A mismatch in any overlapping patched page aborts the whole rescue.
    for (size_t i = 0; i < pages.count; ++i) {
        const PageRecord &record = *pages.records[i];
        Overlap overlap{};
        if (overlapOf(record.fileOffset, fileOffset, size, overlap) &&
            overlapContainsPatch(record, overlap) && !overlapMatchesPatch(record, overlap, copy))
            return 0;
    }
    size_t restoredPages = 0;
    for (size_t i = 0; i < pages.count; ++i) {
        const PageRecord &record = *pages.records[i];
        Overlap overlap{};
        if (!overlapOf(record.fileOffset, fileOffset, size, overlap) ||
            !overlapMatchesPatch(record, overlap, copy))
            continue;
        for (size_t j = 0; j < overlap.length; ++j) {
            const size_t pageIndex = overlap.pageOffset + j;
            if (record.original[pageIndex] != record.patched[pageIndex])
                copy[overlap.bufferOffset + j] = record.original[pageIndex];
        }
        ++restoredPages;
    }
    return restoredPages;
}

inline bool holdsPatchedBytes(const TargetPages &pages, uint64_t fileOffset,
                              const uint8_t *buffer, size_t size) {
    if (!buffer || size == 0)
        return false;
    bool foundPatch = false;
    for (size_t i = 0; i < pages.count; ++i) {
        const PageRecord &record = *pages.records[i];
        Overlap overlap{};
        if (!overlapOf(record.fileOffset, fileOffset, size, overlap) ||
            !overlapContainsPatch(record, overlap))
            continue;
        foundPatch = true;
        // Never restore only part of a verification buffer spanning multiple
        // patched pages. Every relevant page overlap must still match.
        if (!overlapMatchesPatch(record, overlap, buffer))
            return false;
    }
    return foundPatch;
}

// Copies a record out; never returns an internal pointer that could become stale after unlocking.
inline bool getPatchedPage(const TargetPages &pages, uint64_t offset,
                           const uint8_t *data, size_t dataSize, PageRecord &out) {
    if (!data || dataSize < kPageSize || (offset % kPageSize) != 0)
        return false;
    for (size_t i = 0; i < pages.count; ++i) {
        const PageRecord &record = *pages.records[i];
        if (record.valid && record.fileOffset == offset && pageHasPatch(record) &&
            memcmp(data, record.patched, kPageSize) == 0) {
            out = record;
            return true;
        }
    }
    return false;
}

// Identity change invalidates only that binary's records. Caller serializes this operation.
inline bool bindIdentity(TargetState &state, uintptr_t vnodeToken,
                         uint32_t vnodeGeneration) {
    if (vnodeToken == 0)
        return false;
    if (state.identity.valid && state.identity.vnodeToken == vnodeToken &&
        state.identity.vnodeGeneration == vnodeGeneration)
        return false;
    state.identity = {vnodeToken, vnodeGeneration, true};
    clearPageTable(state.pages);
    return true;
}

} // namespace APFSVerify
