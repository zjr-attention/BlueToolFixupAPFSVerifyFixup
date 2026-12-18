// BlueToolFixupAPFSVerifyFixup: 按内核版本分支的 vnop_verify 参数结构。
//
// 运行期按 Darwin 主版本选择与目标 XNU 行匹配的 VerifyArgs 布局。
// 各布局的共同前缀(desc/vp/foffset/buf/bufsize/verifyBlockSize/
// verifyContext/flags)在 Sonoma→Tahoe 间保持不变;macOS 26 (Tahoe)
// 在尾部追加 verifyKind 字段。
//
// 72 字节基布局已对照 Sonoma 14.6.1 (23G93) 与 Sequoia 15.8.3 (24H241)
// Boot KC 验证;80 字节 Tahoe 布局已对照 26.6.2 (25G83) Boot KC 验证。
#pragma once
#include <stddef.h>
#include <stdint.h>

namespace APFSVerify {

// Sonoma (Darwin 23) / Sequoia (Darwin 24):9 字段、72 字节。
// 每个字段偏移已对 Sonoma 与 Sequoia Boot KC 独立验证。
struct VerifyArgsBase {
    void *desc;              // struct vnodeop_desc *
    void *vp;
    int64_t foffset;
    uint8_t *buf;
    size_t bufsize;
    size_t *verifyBlockSize;
    void **verifyContext;
    int32_t flags;
    void *context;
};

static_assert(sizeof(void *) == 8, "VerifyArgsBase is x86_64-only");
static_assert(sizeof(size_t) == 8, "VerifyArgsBase requires 64-bit size_t");
static_assert(sizeof(VerifyArgsBase) == 72, "Unexpected base apfs_vnop_verify argument layout");
static_assert(offsetof(VerifyArgsBase, desc) == 0);
static_assert(offsetof(VerifyArgsBase, vp) == 8);
static_assert(offsetof(VerifyArgsBase, foffset) == 16);
static_assert(offsetof(VerifyArgsBase, buf) == 24);
static_assert(offsetof(VerifyArgsBase, bufsize) == 32);
static_assert(offsetof(VerifyArgsBase, verifyBlockSize) == 40);
static_assert(offsetof(VerifyArgsBase, verifyContext) == 48);
static_assert(offsetof(VerifyArgsBase, flags) == 56);
static_assert(offsetof(VerifyArgsBase, context) == 64);

// Tahoe (Darwin 25, macOS 26):在 Sequoia 布局尾部追加 verifyKind。
// macOS 26 SDK 与 26.6.2 (25G83) Boot KC 均确认该字段位于 offset 0x48;
// _VNOP_VERIFY 构造 0x50 字节参数记录,_apfs_vnop_verify 从 [rdi+0x48] 读取它。
struct VerifyArgsTahoe {
    void *desc;
    void *vp;
    int64_t foffset;
    uint8_t *buf;
    size_t bufsize;
    size_t *verifyBlockSize;
    void **verifyContext;
    int32_t flags;
    void *context;
    void *verifyKind;        // macOS 26 新增字段
};

static_assert(sizeof(VerifyArgsTahoe) == 80, "Unexpected Tahoe apfs_vnop_verify argument layout");
static_assert(offsetof(VerifyArgsTahoe, verifyKind) == 72);

enum class VerifyArgsKind : uint8_t {
    Base72,
    Tahoe80
};

// 运行期按 Darwin 主版本选择 vnop_verify 参数 ABI。
inline VerifyArgsKind verifyArgsKindForKernel(uint32_t kernelMajor) {
    return kernelMajor == 25 ? VerifyArgsKind::Tahoe80 : VerifyArgsKind::Base72;
}

} // namespace APFSVerify
