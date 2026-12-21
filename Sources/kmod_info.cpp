//
//  kmod_info.cpp
//  BlueToolFixupAPFSVerifyFixup
//
//  kext 模块入口与元数据接线(替代 Xcode 自动生成的 *_info.c)。
//
//  背景与根因:工程已设置 GENERATE_KERNEL_MODULE_INFO_FILE = NO,关闭 Xcode 的
//  自动生成。此前自动生成的 info.c 使用占位元数据(MODULE_NAME =
//  com.company.driver.modulename、MODULE_VERSION = 1.0),并把 _realmain /
//  _antimain 置 0。内核加载 kext 时调用 kmod_info.start,即 libkmod.a 的
//  __start 桩;该桩读取 _realmain,发现为 0 后直接返回 KERN_SUCCESS,导致
//  Lilu 插件初始化逻辑(apfsVerifyFixupStart)永远不会被执行。
//
//  正确接线(与正常工作的 Lilu 插件 BlueToolFixup 一致):
//    - kmod_info.name / version 与 Info.plist 的 CFBundleIdentifier / 版本一致;
//    - kmod_info.start / stop 指向 libkmod 的 __start / __stop 桩(源级 _start /
//      _stop);
//    - _realmain / _antimain 指向真实入口 BlueToolFixupAPFSVerifyFixup_kern_start /
//      BlueToolFixupAPFSVerifyFixup_kern_stop(由 Lilu 的 plugin_start.cpp 经 ADDPR 宏定义),
//      __start 桩才会跳转到它们,进而调用 ADDPR(config).pluginStart() ->
//      apfsVerifyFixupStart()。
//
//  符号命名说明:Mach-O 会为 C 符号额外加一个下划线。源级 _start 对应链接器
//  符号 __start(与 libkmod.a 一致),源级 _realmain 对应 __realmain。因此本
//  文件统一使用单下划线的源级名称,与 Xcode 自动生成的 info.c 保持一致。
//

#include <mach/mach_types.h>
#include "../Dependencies/Lilu/Lilu/Headers/kern_util.hpp"

// libkmod.a 提供的入口桩(kmod_info.start / stop 指向它们)。
extern "C" {
kern_return_t _start(kmod_info_t *ki, void *data);
kern_return_t _stop(kmod_info_t *ki, void *data);
}

// 插件真实入口,由 Dependencies/Lilu/Lilu/Library/plugin_start.cpp 定义
// (ADDPR(kern_start) 展开为 BlueToolFixupAPFSVerifyFixup_kern_start)。
extern "C" {
kern_return_t BlueToolFixupAPFSVerifyFixup_kern_start(kmod_info_t *ki, void *data);
kern_return_t BlueToolFixupAPFSVerifyFixup_kern_stop(kmod_info_t *ki, void *data);
}

// 内核通过 kmod_info 识别并启动本 kext。name 与 Info.plist 的
// CFBundleIdentifier(com.github.zjr-attention.BlueToolFixupAPFSVerifyFixup)保持一致。
__attribute__((visibility("default")))
KMOD_EXPLICIT_DECL(com.github.zjr-attention.BlueToolFixupAPFSVerifyFixup, xStringify(MODULE_VERSION), _start, _stop)

// libkmod.a 的 __start / __stop 桩通过 _realmain / _antimain 跳转到真实入口。
// 二者必须非 0,否则桩函数直接返回,内核永远不会初始化本插件。
__private_extern__ kmod_start_func_t *_realmain = BlueToolFixupAPFSVerifyFixup_kern_start;
__private_extern__ kmod_stop_func_t *_antimain = BlueToolFixupAPFSVerifyFixup_kern_stop;

// 链接 cc_kext 运行时所需的编译单元标记。
__private_extern__ int _kext_apple_cc = __APPLE_CC__;
