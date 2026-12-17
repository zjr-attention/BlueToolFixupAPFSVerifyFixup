// Sequoia 15.8.3 (24H241), x86_64 layout of the vnop_verify_args prefix.
// Independently checked against both the VFS _VNOP_VERIFY wrapper and the
// APFS vnode-operation entry in the supplied BootKernelExtensions.kc:
//   _VNOP_VERIFY: 0xffffff80006020a0
//   _vnop_verify_desc: 0xffffff80011982b8
//   _apfs_vnodeop_entries: 0xffffff80031ad0e0
//   _apfs_vnop_verify: 0xffffff800305138c
// The wrapper constructs 0x48 (72) bytes; APFS reads fields at offsets
// 0x08 through 0x38. The descriptor and context occupy 0x00 and 0x40.
// Newer XNU headers may append fields; this is the exact Sequoia 15.x prefix.
#pragma once
#include <stddef.h>
#include <stdint.h>

namespace APFSVerify {

struct SequoiaVerifyArgs {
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

static_assert(sizeof(void *) == 8, "SequoiaVerifyArgs is x86_64-only");
static_assert(sizeof(size_t) == 8, "SequoiaVerifyArgs requires 64-bit size_t");
static_assert(sizeof(SequoiaVerifyArgs) == 72, "Unexpected Sequoia apfs_vnop_verify argument layout");
static_assert(offsetof(SequoiaVerifyArgs, desc) == 0);
static_assert(offsetof(SequoiaVerifyArgs, vp) == 8);
static_assert(offsetof(SequoiaVerifyArgs, foffset) == 16);
static_assert(offsetof(SequoiaVerifyArgs, buf) == 24);
static_assert(offsetof(SequoiaVerifyArgs, bufsize) == 32);
static_assert(offsetof(SequoiaVerifyArgs, verifyBlockSize) == 40);
static_assert(offsetof(SequoiaVerifyArgs, verifyContext) == 48);
static_assert(offsetof(SequoiaVerifyArgs, flags) == 56);
static_assert(offsetof(SequoiaVerifyArgs, context) == 64);

} // namespace APFSVerify
