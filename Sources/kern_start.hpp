#pragma once

#include <Headers/plugin_start.hpp>
#include <Headers/kern_patcher.hpp>
#include <Headers/kern_api.hpp>
#include <Headers/kern_util.hpp>
#include <IOKit/IOLib.h>
#include <sys/vnode.h>
#include <mach/memory_object_types.h>
#include <kern/thread_call.h>

#include "../APFSVerifyRuntime.hpp"
#include "../APFSVerifyKCSymbol.hpp"
#include "../APFSVerifyHookPolicy.hpp"
#include "../APFSVerifySequoiaABI.hpp"

#define MODULE_SHORT "APFSVFY"

void apfsVerifyFixupStart();
