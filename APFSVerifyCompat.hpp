// BlueToolFixupAPFSVerifyFixup: 运行时内核版本兼容策略。
//
// 插件声明支持 Sonoma(Darwin 23)→Tahoe(Darwin 25)的 x86_64 内核:
//   1. ADDPR(config) 声明同一连续范围,范围外由 Lilu 统一拦截;
//   2. 运行期按内核主版本选择 vnop_verify 的 72/80 字节 ABI;
//   3. -apfsverifybeta 只允许越过 Lilu 的版本范围检查,不会绕过 APFS 门禁。
//
// 与 BlueToolFixup 的差异(必须保留的限制):
//   BlueToolFixup 的补丁是"按字节签名查找替换",签名不匹配时自动跳过,
//   因此天然向前兼容;本插件的 APFS hook 是对 _apfs_vnop_verify 的入口
//   hook。Sonoma/Sequoia 使用 72 字节基布局,Tahoe 使用追加 verifyKind 的
//   80 字节布局;入口 prologue 由运行时统一识别,不按构建号登记。
#pragma once
#include "APFSVerifyDiagnostics.hpp"

namespace APFSVerify {

enum CompatKernelVersion : uint32_t {
    CompatSonoma = 23,
    CompatSequoia = 24,
    CompatTahoe = 25,
};

constexpr uint32_t kCompatMinKernel = CompatSonoma;
constexpr uint32_t kCompatMaxKernel = CompatTahoe;

// 与 Sources/kern_start.cpp 中 ADDPR(config) 声明的
// KernelVersion::Sonoma / KernelVersion::Tahoe 保持同步。
static_assert(kCompatMinKernel == CompatSonoma, "kern_start.cpp ADDPR(config) minKernel mismatch");
static_assert(kCompatMaxKernel == CompatTahoe, "kern_start.cpp ADDPR(config) maxKernel mismatch");

// 当前内核是否允许安装 APFS verify hook。
// Sonoma→Tahoe 的 x86_64 主版本支持;范围外即使 beta 强制加载也拒绝 APFS hook。
inline bool apfsVerifyAllowedOnKernel(uint32_t major) {
    return major >= kCompatMinKernel && major <= kCompatMaxKernel;
}

// 插件是否在已声明支持的版本范围内(Lilu shouldLoad 之外的显式自检)。
inline bool withinSupportedKernelRange(uint32_t major) {
    return major >= kCompatMinKernel && major <= kCompatMaxKernel;
}

} // namespace APFSVerify
