// Bounded Mach-O fileset symbol lookup for the running Boot Kernel Collection.
// The reader must reject unreadable ranges; this header has no XNU dependencies.
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <string.h>

namespace APFSVerify {

using KCRead = const uint8_t *(*)(void *context, uint64_t address, uint64_t length);

enum class KCSymbolResult : uint32_t {
    Found = 1,
    InvalidHeader,
    MissingFilesetEntry,
    InvalidKextEntry,
    MissingSymbolTable,
    InvalidSymbolTable,
    MissingSymbol,
    InvalidSymbolAddress
};

namespace kc_detail {
constexpr uint32_t kMachMagic64 = 0xfeedfacf;
constexpr uint32_t kFileTypeFileset = 0x0c;
constexpr uint32_t kFileTypeKext = 0x0b;
constexpr uint32_t kLoadSegment64 = 0x19;
constexpr uint32_t kLoadSymtab = 0x02;
constexpr uint32_t kLoadFilesetEntry = 0x80000035;
constexpr uint32_t kMaxLoadCommands = 1u << 20;
constexpr uint32_t kMaxSymbols = 4u << 20;
constexpr uint32_t kNStab = 0xe0;
constexpr uint32_t kNType = 0x0e;
constexpr uint32_t kNSect = 0x0e;
constexpr uint32_t kVmProtExecute = 0x04;

inline bool addOverflows(uint64_t a, uint64_t b) {
    return b > UINT64_MAX - a;
}
inline uint32_t u32(const uint8_t *p) {
    return uint32_t(p[0]) | (uint32_t(p[1]) << 8) |
           (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24);
}
inline uint64_t u64(const uint8_t *p) {
    return uint64_t(u32(p)) | (uint64_t(u32(p + 4)) << 32);
}
struct Commands { const uint8_t *bytes{}; uint32_t count{}; uint32_t size{}; };

inline bool readCommands(void *ctx, KCRead read, uint64_t address,
                         uint32_t expectedFileType, Commands &out) {
    if (!read) return false;
    const auto *header = read(ctx, address, 32);
    if (!header || u32(header) != kMachMagic64 || u32(header + 12) != expectedFileType)
        return false;
    const uint32_t count = u32(header + 16);
    const uint32_t size = u32(header + 20);
    if (size > kMaxLoadCommands || count > size / 8 || addOverflows(address, 32u + size))
        return false;
    const auto *all = read(ctx, address, 32u + size);
    if (!all) return false;
    uint32_t offset = 0;
    for (uint32_t i = 0; i < count; ++i) {
        if (size - offset < 8) return false;
        const uint32_t commandSize = u32(all + 32 + offset + 4);
        if (commandSize < 8 || commandSize > size - offset) return false;
        offset += commandSize;
    }
    out = {all + 32, count, size};
    return true;
}

template <typename Fn>
inline bool eachCommand(const Commands &commands, Fn fn) {
    uint32_t offset = 0;
    for (uint32_t i = 0; i < commands.count; ++i) {
        const auto *command = commands.bytes + offset;
        const uint32_t id = u32(command);
        const uint32_t size = u32(command + 4);
        if (!fn(id, command, size)) return true;
        offset += size;
    }
    return true;
}

inline bool inSegment(const Commands &commands, uint64_t address,
                      uint64_t length, bool executableOnly) {
    if (length == 0 || addOverflows(address, length)) return false;
    bool found = false;
    eachCommand(commands, [&](uint32_t id, const uint8_t *p, uint32_t size) {
        if (id != kLoadSegment64 || size < 72) return true;
        const uint64_t vm = u64(p + 24), vmSize = u64(p + 32);
        if (addOverflows(vm, vmSize)) return true;
        if (executableOnly && ((u32(p + 60) & kVmProtExecute) == 0 ||
                               memcmp(p + 8, "__LINKEDIT", 10) == 0)) return true;
        if (address >= vm && address + length <= vm + vmSize) {
            found = true;
            return false;
        }
        return true;
    });
    return found;
}
} // namespace kc_detail

// Resolves a defined section symbol from one named kext fileset entry.
// Addresses returned are the in-memory (already slid) VM addresses.
inline KCSymbolResult findKCSymbol(void *context, KCRead read, uint64_t kcAddress,
                                  const char *bundleIdentifier, const char *symbolName,
                                  uint64_t &symbolAddress) {
    using namespace kc_detail;
    symbolAddress = 0;
    if (!read || !bundleIdentifier || !symbolName || !*bundleIdentifier || !*symbolName)
        return KCSymbolResult::InvalidHeader;

    Commands kc;
    if (!readCommands(context, read, kcAddress, kFileTypeFileset, kc))
        return KCSymbolResult::InvalidHeader;

    uint64_t entryAddress = 0;
    const size_t idLength = strlen(bundleIdentifier);
    eachCommand(kc, [&](uint32_t id, const uint8_t *p, uint32_t size) {
        if (id != kLoadFilesetEntry || size < 32) return true;
        const uint32_t stringOffset = u32(p + 24);
        if (stringOffset < 32 || stringOffset >= size || size - stringOffset <= idLength)
            return true;
        if (memcmp(p + stringOffset, bundleIdentifier, idLength + 1) == 0) {
            entryAddress = u64(p + 8);
            return false;
        }
        return true;
    });
    if (!entryAddress) return KCSymbolResult::MissingFilesetEntry;
    if (!inSegment(kc, entryAddress, 32, false)) return KCSymbolResult::InvalidKextEntry;

    const auto *kextHeader = read(context, entryAddress, 32);
    if (!kextHeader || u32(kextHeader) != kMachMagic64 || u32(kextHeader + 12) != kFileTypeKext)
        return KCSymbolResult::InvalidKextEntry;
    const uint32_t commandBytes = u32(kextHeader + 20);
    if (commandBytes > kMaxLoadCommands || addOverflows(32, commandBytes) ||
        !inSegment(kc, entryAddress, 32u + commandBytes, false))
        return KCSymbolResult::InvalidKextEntry;

    Commands kext;
    if (!readCommands(context, read, entryAddress, kFileTypeKext, kext))
        return KCSymbolResult::InvalidKextEntry;

    bool haveLinkedit = false, haveSymtab = false;
    uint64_t linkVm = 0, linkSize = 0, linkFile = 0;
    uint32_t symOffset = 0, symbolCount = 0, stringOffset = 0, stringSize = 0;
    eachCommand(kext, [&](uint32_t id, const uint8_t *p, uint32_t size) {
        if (id == kLoadSegment64 && size >= 72 && !haveLinkedit &&
            memcmp(p + 8, "__LINKEDIT", 10) == 0) {
            haveLinkedit = true;
            linkVm = u64(p + 24);
            linkSize = u64(p + 32);
            linkFile = u64(p + 40);
        } else if (id == kLoadSymtab && size >= 24 && !haveSymtab) {
            haveSymtab = true;
            symOffset = u32(p + 8);
            symbolCount = u32(p + 12);
            stringOffset = u32(p + 16);
            stringSize = u32(p + 20);
        }
        return true;
    });
    if (!haveLinkedit || !haveSymtab || !symbolCount || !stringSize)
        return KCSymbolResult::MissingSymbolTable;

    const uint64_t symbolBytes = uint64_t(symbolCount) * 16;
    if (symbolCount > kMaxSymbols || symOffset < linkFile || stringOffset < linkFile ||
        uint64_t(symOffset - linkFile) > linkSize || symbolBytes > linkSize - (symOffset - linkFile) ||
        uint64_t(stringOffset - linkFile) > linkSize || stringSize > linkSize - (stringOffset - linkFile) ||
        addOverflows(linkVm, symOffset - linkFile) || addOverflows(linkVm, stringOffset - linkFile))
        return KCSymbolResult::InvalidSymbolTable;

    const uint64_t symbolsAddress = linkVm + (symOffset - linkFile);
    const uint64_t stringsAddress = linkVm + (stringOffset - linkFile);
    if (!inSegment(kc, symbolsAddress, symbolBytes, false) ||
        !inSegment(kc, stringsAddress, stringSize, false))
        return KCSymbolResult::InvalidSymbolTable;
    const auto *symbols = read(context, symbolsAddress, symbolBytes);
    const auto *strings = read(context, stringsAddress, stringSize);
    if (!symbols || !strings) return KCSymbolResult::InvalidSymbolTable;

    const size_t wantedLength = strlen(symbolName);
    for (uint32_t i = 0; i < symbolCount; ++i) {
        const auto *entry = symbols + uint64_t(i) * 16;
        const uint32_t nameOffset = u32(entry);
        const uint8_t type = entry[4];
        if ((type & kNStab) || (type & kNType) != kNSect) continue;
        if (nameOffset >= stringSize || stringSize - nameOffset <= wantedLength ||
            memcmp(strings + nameOffset, symbolName, wantedLength + 1) != 0) continue;
        const uint64_t value = u64(entry + 8);
        if (!inSegment(kext, value, 1, true)) return KCSymbolResult::InvalidSymbolAddress;
        symbolAddress = value;
        return KCSymbolResult::Found;
    }
    return KCSymbolResult::MissingSymbol;
}

} // namespace APFSVerify
