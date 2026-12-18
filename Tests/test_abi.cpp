#include "../APFSVerifyArgs.hpp"
#include <cassert>
#include <cstdio>
int main() {
    // 按版本分发的参数布局(APFSVerifyArgs.hpp):Sonoma/Sequoia 共用
    // 72 字节基布局;Tahoe 在尾部追加 verifyKind(80 字节)。
    static_assert(sizeof(APFSVerify::VerifyArgsBase) == 72);
    static_assert(offsetof(APFSVerify::VerifyArgsBase, flags) == 56);
    static_assert(sizeof(APFSVerify::VerifyArgsTahoe) == 80);
    static_assert(offsetof(APFSVerify::VerifyArgsTahoe, verifyKind) == 72);
    // 基布局与 Tahoe 布局的共同前缀必须逐字段一致。
    static_assert(offsetof(APFSVerify::VerifyArgsTahoe, desc) == 0);
    static_assert(offsetof(APFSVerify::VerifyArgsTahoe, vp) == 8);
    static_assert(offsetof(APFSVerify::VerifyArgsTahoe, foffset) == 16);
    static_assert(offsetof(APFSVerify::VerifyArgsTahoe, buf) == 24);
    static_assert(offsetof(APFSVerify::VerifyArgsTahoe, bufsize) == 32);
    static_assert(offsetof(APFSVerify::VerifyArgsTahoe, verifyBlockSize) == 40);
    static_assert(offsetof(APFSVerify::VerifyArgsTahoe, verifyContext) == 48);
    static_assert(offsetof(APFSVerify::VerifyArgsTahoe, flags) == 56);
    static_assert(offsetof(APFSVerify::VerifyArgsTahoe, context) == 64);
    assert(APFSVerify::verifyArgsKindForKernel(23) == APFSVerify::VerifyArgsKind::Base72);
    assert(APFSVerify::verifyArgsKindForKernel(24) == APFSVerify::VerifyArgsKind::Base72);
    assert(APFSVerify::verifyArgsKindForKernel(25) == APFSVerify::VerifyArgsKind::Tahoe80);
    std::puts("APFSVerifyABI: Sonoma/Sequoia/Tahoe layout assertions passed (host x86_64)");
}
