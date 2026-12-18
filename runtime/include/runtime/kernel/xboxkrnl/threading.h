/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2015 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 *
 * @modified    Tom Clay, 2026 - Adapted for Runtime runtime
 */

#pragma once

#include <runtime/ppc/context.h>
#include <runtime/system/xevent.h>
#include <runtime/system/xthread.h>
#include <runtime/system/xtypes.h>
#include <runtime/types.h>

namespace runtime::kernel::xboxkrnl {

uint32_t xeNtSetEvent(uint32_t handle, runtime::be<uint32_t>* previous_state_ptr);
uint32_t xeNtClearEvent(uint32_t handle);

uint32_t xeNtWaitForMultipleObjectsEx(uint32_t count, runtime::be<uint32_t>* handles,
                                      uint32_t wait_type, uint32_t wait_mode, uint32_t alertable,
                                      uint64_t* timeout_ptr);

uint32_t xeKeWaitForSingleObject(void* object_ptr, uint32_t wait_reason, uint32_t processor_mode,
                                 uint32_t alertable, uint64_t* timeout_ptr);
uint32_t xeKeSetEvent(runtime::system::X_KEVENT* event_ptr, uint32_t increment, uint32_t wait);

// Guest-memory spinlock helpers (PPCContext* for r13/PCR access)
uint32_t xeKeKfAcquireSpinLock(PPCContext* ctx, runtime::X_KSPINLOCK* lock, bool change_irql = true);
void xeKeKfReleaseSpinLock(PPCContext* ctx, runtime::X_KSPINLOCK* lock, uint32_t old_irql,
                           bool change_irql = true);

// Guest-memory APC helpers
void xeKeInitializeApc(runtime::system::XAPC* apc, uint32_t thread_ptr, uint32_t kernel_routine,
                       uint32_t rundown_routine, uint32_t normal_routine, uint32_t apc_mode,
                       uint32_t normal_context);
uint32_t xeKeInsertQueueApc(runtime::system::XAPC* apc, uint32_t arg1, uint32_t arg2,
                            uint32_t priority_increment, PPCContext* ctx);

// Opt-in : le changement de fibre du SDK (saut a KeSetCurrentStackPointers) bascule aussi la pile hote (voir xboxkrnl_threading.cpp).
void EnableHostFiberSwitch(bool enable);
// Per thread: true while a guest switch that changes host stacks itself (XAM's, xam_fiber_switch.cpp) is running, so that
// KeSetCurrentStackPointers only updates the guest stack pointers.
void SuppressHostFiberSwitch(bool suppress);

}  // namespace runtime::kernel::xboxkrnl
