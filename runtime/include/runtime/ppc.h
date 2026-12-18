/**
 * @file        ppc.h
 * @brief       PPC recompilation support -- umbrella header
 *
 * @copyright   Copyright (c) 2026 Tom Clay <tomc@tctechstuff.com>
 *              All rights reserved.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#pragma once

#include <runtime/hook.h>
#include <runtime/types.h>

#include <runtime/ppc/context.h>
#include <runtime/ppc/function.h>
#include <runtime/ppc/intrinsics.h>
#include <runtime/ppc/stack.h>

// Consumer-facing using declarations
using runtime::ppc::FindPPCFuncByName;
using runtime::ppc::GetPPCFuncRegistry;
using runtime::ppc::GuestToHostFunction;
using runtime::ppc::HostToGuestFunction;
using runtime::ppc::ImportFunction;
