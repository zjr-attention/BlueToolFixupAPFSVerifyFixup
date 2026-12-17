// BlueToolFixupAPFSVerifyFixup: 运行时内核版本兼容策略。
//
// 设计参照 BlueToolFixup 2.7.2(acidanthera/BrcmPatchRAM)的版本兼容方式:
//   1. 声明范围:ADDPR(config) 的 minKernel = Monterey、maxKernel = Tahoe,
//      与 BlueToolFixup 完全一致,由 Lilu shouldLoad()/compatibleKernel()
//      统一拦截范围外的系统(返回 Error::IncompatibleOS);
//   2. 运行时行为按 getKernelVersion()/getKernelMinorVersion() 分发,
//      而不是钉死单一构建;
//   3. betaArg 机制沿用 BlueToolFixup 的 -btlfxbeta 模式(本插件为
//      -apfsverifybeta),允许 beta 系统越过范围检查。
//
// 与 BlueToolFixup 的差异(必须保留的限制):
//   BlueToolFixup 的补丁是"按字节签名查找替换",签名不匹配时自动跳过,
//   因此天然向前兼容;本插件的 APFS hook 是对 _apfs_vnop_verify 的入口
//   hook,且 SequoiaVerifyArgs 布局按 Darwin 24 校验过。为保持 fail-closed,
//   APFS hook 仅在已提取入口签名的 Sequoia 构建上启用;Monterey→Sonoma
//   上插件可加载并提供 _cs_validate_page 页面跟踪,APFS hook 显式禁用并
//   发布 UnsupportedKernel 状态。其他 Sequoia 构建仍按入口签名比对决定,
//   未收录签名的构建保持拒绝安装(fail-closed)。
#pragma once
#include "APFSVerifyDiagnostics.hpp"

namespace APFSVerify {

// 与 BlueToolFixup 声明的 supported kernel 范围保持一致。
enum CompatKernelVersion : uint32_t {
    CompatMonterey = 21,
    CompatVentura = 22,
    CompatSonoma = 23,
    CompatSequoia = 24,
    CompatTahoe = 25
};

constexpr uint32_t kCompatMinKernel = CompatMonterey;
constexpr uint32_t kCompatMaxKernel = CompatTahoe;

// 与 Sources/kern_start.cpp 中 ADDPR(config) 声明的
// KernelVersion::Monterey / KernelVersion::Tahoe 保持同步。
static_assert(kCompatMinKernel == CompatMonterey, "kern_start.cpp ADDPR(config) minKernel mismatch");
static_assert(kCompatMaxKernel == CompatTahoe, "kern_start.cpp ADDPR(config) maxKernel mismatch");

// 已提取原始入口签名的 Sequoia 构建白名单。
// 目前唯一经过 BootKernelExtensions.kc 静态验证的构建:macOS 15.8.3 (24H241)。
// 新增构建必须先提取并收录其 _cs_validate_page / _apfs_vnop_verify 原始
// prologue(见 APFSVerifyHookPolicy.hpp),再在此登记。
inline bool isVerifiedSequoiaBuild(uint32_t build) {
    return build == 24 /* 24H241, macOS 15.8.3 */;
}

// 当前内核是否允许安装 APFS verify hook。
// 仅 Sequoia(Darwin 24)且构建已收录时允许;其余版本一律拒绝(fail-closed),
// 与 README 中"APFS hook 目前只在 15.x 验证"的边界一致。
inline bool apfsVerifyAllowedOnKernel(uint32_t major, uint32_t build) {
    return major == CompatSequoia && isVerifiedSequoiaBuild(build);
}

// 插件是否在已声明支持的版本范围内(Lilu shouldLoad 之外的显式自检)。
inline bool withinSupportedKernelRange(uint32_t major) {
    return major >= kCompatMinKernel && major <= kCompatMaxKernel;
}

} // namespace APFSVerify
