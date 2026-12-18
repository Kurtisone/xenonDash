/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2022 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 *
 * @modified    Tom Clay, 2026 - Adapted for Runtime runtime
 */

#include <runtime/kernel/xam/private.h>
#include <runtime/hook.h>
#include <runtime/types.h>
#include <runtime/system/kernel_state.h>
#include <runtime/system/xtypes.h>

// Disable warnings about unused parameters for kernel functions
#pragma GCC diagnostic ignored "-Wunused-parameter"

namespace runtime {
namespace kernel {
namespace xam {

u32 XamPartyGetUserList_entry(u32 player_count, mapped_u32 party_list) {
  // 5345085D wants specifically this code to skip loading party data.
  // This code is not documented in NT_STATUS code list
  return 0x807D0003;
}

u32 XamPartySendGameInvites_entry(u32 r3, u32 r4, u32 r5) {
  return X_ERROR_FUNCTION_FAILED;
}

u32 XamPartySetCustomData_entry(u32 r3, u32 r4, u32 r5) {
  return X_ERROR_FUNCTION_FAILED;
}

u32 XamPartyGetBandwidth_entry(u32 r3, u32 r4) {
  return X_ERROR_FUNCTION_FAILED;
}

}  // namespace xam
}  // namespace kernel
}  // namespace runtime

RT_EXPORT(__imp__XamPartyGetUserList, runtime::kernel::xam::XamPartyGetUserList_entry)
RT_EXPORT(__imp__XamPartySendGameInvites, runtime::kernel::xam::XamPartySendGameInvites_entry)
RT_EXPORT(__imp__XamPartySetCustomData, runtime::kernel::xam::XamPartySetCustomData_entry)
RT_EXPORT(__imp__XamPartyGetBandwidth, runtime::kernel::xam::XamPartyGetBandwidth_entry)

RT_EXPORT_STUB(__imp__XamPartyAddLocalUsers);
RT_EXPORT_STUB(__imp__XamPartyAutomationInprocCall);
RT_EXPORT_STUB(__imp__XamPartyCreate);
RT_EXPORT_STUB(__imp__XamPartyGetAccessLevel);
RT_EXPORT_STUB(__imp__XamPartyGetFormation);
RT_EXPORT_STUB(__imp__XamPartyGetInfo);
RT_EXPORT_STUB(__imp__XamPartyGetInfoEx);
RT_EXPORT_STUB(__imp__XamPartyGetJoinable);
RT_EXPORT_STUB(__imp__XamPartyGetNetworkCounters);
RT_EXPORT_STUB(__imp__XamPartyGetRoutingTable);
RT_EXPORT_STUB(__imp__XamPartyGetState);
RT_EXPORT_STUB(__imp__XamPartyGetUserListInternal);
RT_EXPORT_STUB(__imp__XamPartyIsCoordinator);
RT_EXPORT_STUB(__imp__XamPartyJoin);
RT_EXPORT_STUB(__imp__XamPartyJoinEx);
RT_EXPORT_STUB(__imp__XamPartyKickUser);
RT_EXPORT_STUB(__imp__XamPartyLeave);
RT_EXPORT_STUB(__imp__XamPartyOverrideNatType);
RT_EXPORT_STUB(__imp__XamPartyRemoveLocalUsers);
RT_EXPORT_STUB(__imp__XamPartySendInvite);
RT_EXPORT_STUB(__imp__XamPartySendInviteDeprecated);
RT_EXPORT_STUB(__imp__XamPartySetConnectivityGraph);
RT_EXPORT_STUB(__imp__XamPartySetJoinable);
RT_EXPORT_STUB(__imp__XamPartySetTestDelay);
RT_EXPORT_STUB(__imp__XamPartySetTestFlags);
