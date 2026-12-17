// BlueToolFixupAPFSVerifyFixup: 按内核版本分支的 vnop_verify 参数结构。
//
// 兼容方式参照 BTLEAdvFixup(其页面 hook 沿袭 BlueToolFixup):
// 用编译期宏选择与目标 XNU 行匹配的 VerifyArgs 布局,而不是钉死
// 单一构建。各布局的共同前缀(desc/vp/foffset/buf/bufsize/
// verifyBlockSize/verifyContext/flags)在 Sonoma→Sequoia 间不变;
// macOS 26 (Tahoe, Darwin 25) 在尾部追加了 verifyKind 字段。
//
// 注意:Sequoia 布局(72 字节)已对 24H241 Boot KC 做过二进制验证;
// Sonoma 布局基于同代 XNU 头文件推断,Tahoe 布局基于上游
// BTLEAdvFixup 的对应定义,均未经目标二进制独立验证,上线前
// 须按 README "Version compatibility" 的流程在目标构建上复核。
#pragma once
#include <stddef.h>
#include <stdint.h>

namespace APFSVerify {

// Sonoma (Darwin 23) 及之前 / Sequoia (Darwin 24):9 字段、72 字节。
// Sequoia 布局的每个字段偏移都已对 24H241 BootKernelExtensions.kc
// 独立验证(见 APFSVerifySequoiaABI.hpp)。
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
// 布局参照上游 BTLEAdvFixup 的 VerifyArgs 定义;未经目标二进制
// 独立验证,启用前须在目标构建上复核(见文件头注释)。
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

// 当前工程为单架构(x86_64)单目标构建,默认使用 Sequoia 布局;
// 未来若按 BTLEAdvFixup 的方式做按版本分发的多目标构建,可在此
// 或调用点按内核版本选择类型。runApfsVerify 为模板,两种布局
// 共享同一套编排逻辑。
using KernelVerifyArgs = VerifyArgsBase;

} // namespace APFSVerify
