/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2022 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 *
 * @modified    Tom Clay, 2026 - Adapted for ReXGlue runtime
 */

// Disable warnings about unused parameters for kernel functions
#pragma GCC diagnostic ignored "-Wunused-parameter"

#include <atomic>
#include <cstring>
#include <map>
#include <mutex>

#include <rex/kernel/xboxkrnl/private.h>
#include <rex/logging.h>
#include <rex/hook.h>
#include <rex/types.h>
#include <rex/system/kernel_state.h>
#include <rex/system/xthread.h>
#include <rex/system/xtypes.h>

namespace rex::kernel::xboxkrnl {

// Camera (Kinect) device request: no sensor is attached, report "device not connected".
u32 PsCamDeviceRequest_entry(u32 a, u32 b, u32 c, u32 d) {
  return 0xC000009D;  // STATUS_DEVICE_NOT_CONNECTED
}

// NIC virtuelle : adaptateur Ethernet présent, câble débranché ; rien n'est émis ni reçu. Valeurs décodées aux sites
// `__imp__Nic*` de la pile réseau de XAM (docs/xam_recompile.md, « Network (virtual NIC) »).
constexpr u32 kNicHandle = 0x4E494301;
constexpr u32 kNicLinkAdapterPresent = 0x00010000;  // sans lui, la machine à états XNet ne fait rien (8192CF40)
constexpr u32 kStatusNotImplemented = 0xC0000002;

// Options en écriture/lecture (4 octets) : 10033 et 10035 seulement (sites 81923F00, 81924270) ; le reste = NOT_IMPLEMENTED
// (XNetGetOpt/SetOpt le traduit en WSAEINVAL 10022).
std::mutex g_nic_mutex;
std::map<u32, u32> g_nic_options;
std::atomic<uint32_t> g_nic_xmit_drops{0};

// NicAttach(params, &handle) : params = {[0] défaut, [4]=26, [8]=contexte, [12]=réception (819240A0), [16]=fin d'émission
// (81924158(contexte, paquet)), [20]=changement de lien (819241C0)}. Réception et changement de lien ne sont jamais appelés
// (aucun paquet, lien constant).
u32 g_nic_context = 0;
u32 g_nic_xmit_done = 0;

u32 NicAttach_entry(mapped_u32 params, mapped_u32 out_handle) {
  if (params) {
    g_nic_context = params.host_address()[2];
    g_nic_xmit_done = params.host_address()[4];
  }
  if (out_handle) {
    *out_handle = kNicHandle;
  }
  return 0;
}

u32 NicDetach_entry(u32 handle) {
  return 0;
}

// Aucune émission en attente (lien absent) : la boucle `while (*(ctx+164) > 0) NicFlushXmitQueue` de XAM ne tourne pas.
void NicFlushXmitQueue_entry(u32 handle) {}

// Bits (décodés) : 0x1 lien actif, 0x2/0x4 100/10 Mbps, 0x8 duplex, 0x20 débit/média lisibles par NicGetOpt, 0x10000 adaptateur présent.
u32 NicGetLinkState_entry() {
  return kNicLinkAdapterPresent;
}

u32 NicGetOpt_entry(u32 handle, u32 option, mapped_void buffer, mapped_u32 size) {
  std::lock_guard<std::mutex> lock(g_nic_mutex);
  auto it = g_nic_options.find(option);
  if (it == g_nic_options.end() || !buffer || !size || size.value() < 4) {
    return kStatusNotImplemented;
  }
  *reinterpret_cast<be_u32*>(buffer.host_address()) = it->second;
  *size = 4;
  return 0;
}

u32 NicSetOpt_entry(u32 handle, u32 option, mapped_void buffer, u32 size) {
  if ((option != 10033 && option != 10035) || !buffer || size != 4) {
    return kStatusNotImplemented;
  }
  std::lock_guard<std::mutex> lock(g_nic_mutex);
  g_nic_options[option] = *reinterpret_cast<be_u32*>(buffer.host_address());
  return 0;
}

// NicGetStats(-1, tampon 72 octets = 6 u64 puis 6 u32) : compteurs à zéro (sites sub_8190ED78, sub_81AE8270, sub_81AE8718).
// ⚠ common/src/xam_kernel_stubs.cpp accroche déjà NicGetLinkState (0x10000) et NicGetStats (72 octets) : elle l'emporte au lien.
u32 NicGetStats_entry(u32 handle, mapped_void stats) {
  if (stats) {
    std::memset(stats.host_address(), 0, 72);
  }
  return 0;
}

void NicSetUnicastAddress_entry(u32 handle, mapped_void mac, u32 flag) {}

void NicUpdateMcastMembership_entry(u32 handle, mapped_void list, u32 count) {}

// NicXmit(handle, flag, trame, longueur, paquet) : le paquet (SSDP de NetDll_UpnpSearchCreate, mesuré 17/12) est abandonné, rien ne sort.
// XAM a incrémenté ctx+164 avant l'appel et attend la fin d'émission (81924158) pour le décrémenter : rappel en DPC, comme le
// matériel. Paquet : [0] données, [4] u16 taille, [8] drapeaux, [16] argument et [20] routine de complétion de l'émetteur.
u32 NicXmit_entry(u32 handle, u32 flag, u32 frame, u32 length, u32 packet) {
  if (g_nic_xmit_drops.fetch_add(1) == 0) {
    REXKRNL_WARN("NicXmit : paquet abandonné (lien absent), len={} paquet={:08X}", length, packet);
  }
  auto* ks = REX_KERNEL_STATE();
  const u32 done = g_nic_xmit_done;
  const u32 context = g_nic_context;
  if (done) {
    ks->QueueDeferred([ks, done, context, packet]() {
      auto* thread = rex::system::XThread::GetCurrentThread();
      uint64_t args[] = {context, packet};
      auto scope = ks->BeginDPCImpersonation();
      ks->function_dispatcher()->ExecuteDpc(thread->thread_state(), done, args, 2);
      ks->EndDPCImpersonation(scope);
    });
  }
  return 0;
}


void KeEnableFpuExceptions_entry(u32 enabled) {
  // TODO(benvanik): can we do anything about exceptions?
}

}  // namespace rex::kernel::xboxkrnl

REX_EXPORT(__imp__KeEnableFpuExceptions, rex::kernel::xboxkrnl::KeEnableFpuExceptions_entry)

REX_EXPORT_STUB(__imp__ExSetBetaFeaturesEnabled);
REX_EXPORT_STUB(__imp__ExIsBetaFeatureEnabled);
// Aucune animation de démarrage : retour ignoré par les 2 sites de XAM.
REX_EXPORT_NOEFFECT(__imp__AniBlockOnAnimation, 0);
REX_EXPORT_STUB_RETURN(__imp__AniTerminateAnimation, 0);
REX_EXPORT_STUB_RETURN(__imp__AniSetLogo, 0);
REX_EXPORT_STUB_RETURN(__imp__AniStartBootAnimation, 0);
REX_EXPORT_STUB_RETURN(__imp__EtxConsumerDisableEventType, 0);
// Aucun consommateur de journal d'événements ; sites 81B3B898/81B3B680 : `blt` = échec, 0 = succès.
REX_EXPORT_NOEFFECT(__imp__EtxConsumerEnableEventType, 0);
REX_EXPORT_STUB(__imp__EtxConsumerProcessLogs);
REX_EXPORT_STUB(__imp__EtxConsumerRegister);
REX_EXPORT_STUB(__imp__EtxConsumerUnregister);
REX_EXPORT_STUB(__imp__EtxProducerLog);
REX_EXPORT_STUB(__imp__EtxProducerLogV);
REX_EXPORT_STUB_RETURN(__imp__EtxProducerRegister, 0);
REX_EXPORT_STUB_RETURN(__imp__EtxProducerUnregister, 0);
REX_EXPORT_NOEFFECT(__imp__EtxConsumerFlushBuffers, 0);
REX_EXPORT_STUB(__imp__EtxProducerLogXwpp);
REX_EXPORT_STUB(__imp__EtxProducerLogXwppV);
REX_EXPORT_STUB(__imp__EtxBufferRegister);
REX_EXPORT_STUB(__imp__EtxBufferUnregister);
REX_EXPORT_STUB(__imp__KeEnablePPUPerformanceMonitor);
REX_EXPORT_STUB_RETURN(__imp__KeEnterUserMode, 0);
REX_EXPORT_STUB(__imp__KeLeaveUserMode);
REX_EXPORT_STUB(__imp__KeCreateUserMode);
REX_EXPORT_STUB(__imp__KeDeleteUserMode);
REX_EXPORT_STUB(__imp__KeEnablePFMInterrupt);
REX_EXPORT_STUB(__imp__KeDisablePFMInterrupt);
REX_EXPORT_STUB(__imp__KeSetProfilerISR);
REX_EXPORT_STUB(__imp__KeGetVidInfo);
REX_EXPORT_STUB(__imp__KeExecuteOnProtectedStack);
REX_EXPORT_STUB(__imp__EmaExecute);
REX_EXPORT_STUB(__imp__ExRegisterThreadNotification);
REX_EXPORT_STUB(__imp__ExTerminateTitleProcess);
REX_EXPORT_STUB(__imp__ExFreeDebugPool);
REX_EXPORT_STUB(__imp__ExReadModifyWriteXConfigSettingUlong);
REX_EXPORT_STUB(__imp__ExRegisterXConfigNotification);
REX_EXPORT_STUB(__imp__ExCancelAlarm);
REX_EXPORT_STUB(__imp__ExInitializeAlarm);
REX_EXPORT_STUB(__imp__ExSetAlarm);
REX_EXPORT_STUB(__imp__KeBlowFuses);
REX_EXPORT_STUB(__imp__KeGetPMWRegister);
REX_EXPORT_STUB(__imp__KeGetPRVRegister);
REX_EXPORT_STUB(__imp__KeGetSocRegister);
REX_EXPORT_STUB(__imp__KeGetSpecialPurposeRegister);
REX_EXPORT_STUB(__imp__KeSetPMWRegister);
REX_EXPORT_STUB(__imp__KeSetPowerMode);
REX_EXPORT_STUB(__imp__KeSetPRVRegister);
REX_EXPORT_STUB(__imp__KeSetSocRegister);
REX_EXPORT_STUB(__imp__KeSetSpecialPurposeRegister);
REX_EXPORT_STUB(__imp__KeCallAndBlockOnDpcRoutine);
REX_EXPORT_STUB(__imp__KeCallAndWaitForDpcRoutine);
REX_EXPORT_STUB(__imp__KeSetPageRelocationCallback);
REX_EXPORT_STUB(__imp__KeRegisterSwapNotification);

REX_EXPORT_STUB(__imp__DetroitDeviceRequest);
REX_EXPORT_STUB(__imp__IptvGetAesCtrTransform);
REX_EXPORT_STUB(__imp__IptvGetSessionKeyHash);
REX_EXPORT_STUB(__imp__IptvSetBoundaryKey);
REX_EXPORT_STUB(__imp__IptvSetSessionKey);
REX_EXPORT_STUB(__imp__IptvVerifyOmac1Signature);
REX_EXPORT_STUB(__imp__McaDeviceRequest);
REX_EXPORT_STUB(__imp__MicDeviceRequest);
REX_EXPORT_STUB(__imp__MtpdBeginTransaction);
REX_EXPORT_STUB(__imp__MtpdCancelTransaction);
REX_EXPORT_STUB(__imp__MtpdEndTransaction);
REX_EXPORT_STUB(__imp__MtpdGetCurrentDevices);
REX_EXPORT_STUB(__imp__MtpdReadData);
REX_EXPORT_STUB(__imp__MtpdReadEvent);
REX_EXPORT_STUB(__imp__MtpdResetDevice);
REX_EXPORT_STUB(__imp__MtpdSendData);
REX_EXPORT_STUB(__imp__MtpdVerifyProximity);
REX_EXPORT(__imp__NicAttach, rex::kernel::xboxkrnl::NicAttach_entry)
REX_EXPORT(__imp__NicDetach, rex::kernel::xboxkrnl::NicDetach_entry)
REX_EXPORT(__imp__NicFlushXmitQueue, rex::kernel::xboxkrnl::NicFlushXmitQueue_entry)
REX_EXPORT(__imp__NicGetLinkState, rex::kernel::xboxkrnl::NicGetLinkState_entry)
REX_EXPORT(__imp__NicGetOpt, rex::kernel::xboxkrnl::NicGetOpt_entry)
REX_EXPORT(__imp__NicGetStats, rex::kernel::xboxkrnl::NicGetStats_entry)
REX_EXPORT_STUB(__imp__NicRegisterDevice);
REX_EXPORT(__imp__NicSetOpt, rex::kernel::xboxkrnl::NicSetOpt_entry)
REX_EXPORT(__imp__NicSetUnicastAddress, rex::kernel::xboxkrnl::NicSetUnicastAddress_entry)
REX_EXPORT_STUB(__imp__NicShutdown);
REX_EXPORT_STUB(__imp__NicUnregisterDevice);
REX_EXPORT(__imp__NicUpdateMcastMembership, rex::kernel::xboxkrnl::NicUpdateMcastMembership_entry)
REX_EXPORT(__imp__NicXmit, rex::kernel::xboxkrnl::NicXmit_entry)
REX_EXPORT_STUB(__imp__NomnilGetExtension);
REX_EXPORT_STUB(__imp__NomnilSetLed);
REX_EXPORT_STUB(__imp__NomnilStartCloseDevice);
REX_EXPORT_STUB(__imp__NullCableRequest);
REX_EXPORT(__imp__PsCamDeviceRequest, rex::kernel::xboxkrnl::PsCamDeviceRequest_entry)
REX_EXPORT_STUB(__imp__RmcDeviceRequest);
REX_EXPORT_STUB(__imp__TidDeviceRequest);
REX_EXPORT_STUB(__imp__TitleDeviceAuthRequest);
REX_EXPORT_STUB(__imp__UsbdAddDeviceComplete);
REX_EXPORT_STUB(__imp__UsbdCallAndBlockOnDpcRoutine);
REX_EXPORT_STUB(__imp__UsbdCancelAsyncTransfer);
REX_EXPORT_STUB(__imp__UsbdCancelTimer);
REX_EXPORT_STUB(__imp__UsbdEnableDisableRootHubPort);
REX_EXPORT_STUB(__imp__UsbdGetDeviceDescriptor);
REX_EXPORT_STUB(__imp__UsbdGetDeviceRootPortType);
REX_EXPORT_STUB(__imp__UsbdGetDeviceSpeed);
REX_EXPORT_STUB(__imp__UsbdGetDeviceTopology);
REX_EXPORT_STUB(__imp__UsbdGetEndpointDescriptor);
REX_EXPORT_STUB(__imp__UsbdGetNatalHardwareVersion);
REX_EXPORT_STUB(__imp__UsbdGetNatalHub);
REX_EXPORT_STUB(__imp__UsbdGetPortDeviceNode);
REX_EXPORT_STUB(__imp__UsbdGetRequiredDrivers);
REX_EXPORT_STUB(__imp__UsbdGetRootHubDeviceNode);
REX_EXPORT_STUB(__imp__UsbdIsDeviceAuthenticated);
REX_EXPORT_STUB(__imp__UsbdNatalHubRegisterNotificationCallback);
REX_EXPORT_STUB(__imp__UsbdOpenDefaultEndpoint);
REX_EXPORT_STUB(__imp__UsbdOpenEndpoint);
REX_EXPORT_STUB(__imp__UsbdQueueAsyncTransfer);
REX_EXPORT_STUB(__imp__UsbdQueueCloseDefaultEndpoint);
REX_EXPORT_STUB(__imp__UsbdQueueCloseEndpoint);
REX_EXPORT_STUB(__imp__UsbdQueueIsochTransfer);
REX_EXPORT_STUB(__imp__UsbdRegisterDriverObject);
REX_EXPORT_STUB(__imp__UsbdRemoveDeviceComplete);
REX_EXPORT_STUB(__imp__UsbdResetDevice);
REX_EXPORT_STUB(__imp__UsbdResetEndpoint);
REX_EXPORT_STUB(__imp__UsbdSetTimer);
REX_EXPORT_STUB(__imp__UsbdTitleDriverResetAllUnrecognizedPorts);
REX_EXPORT_STUB(__imp__UsbdTitleDriverSetUnrecognizedPort);
REX_EXPORT_STUB(__imp__UsbdUnregisterDriverObject);
REX_EXPORT_STUB(__imp__VeSetHandlers);
REX_EXPORT_STUB(__imp__VgcHandler_SetHandlers);
REX_EXPORT_STUB(__imp__VvcHandlerCancelTransfers);
REX_EXPORT_STUB(__imp__VvcHandlerRetrieveVoiceExtension);
REX_EXPORT_STUB(__imp__WifiBeginAuthentication);
REX_EXPORT_STUB(__imp__WifiCalculateRegulatoryDomain);
REX_EXPORT_STUB(__imp__WifiChannelToFrequency);
REX_EXPORT_STUB(__imp__WifiCheckCounterMeasures);
REX_EXPORT_STUB(__imp__WifiChooseAuthenCipherSetFromBSSID);
REX_EXPORT_STUB(__imp__WifiCompleteAuthentication);
REX_EXPORT_STUB(__imp__WifiDeduceNetworkType);
REX_EXPORT_STUB(__imp__WifiGetAssociationIE);
REX_EXPORT_STUB(__imp__WifiOnMICError);
REX_EXPORT_STUB(__imp__WifiPrepareAuthenticationContext);
REX_EXPORT_STUB(__imp__WifiRecvEAPOLPacket);
REX_EXPORT_STUB(__imp__WifiSelectAdHocChannel);
REX_EXPORT_STUB(__imp__XVoicedActivate);
REX_EXPORT_STUB(__imp__XVoicedClose);
REX_EXPORT_STUB(__imp__XVoicedGetBatteryStatus);
REX_EXPORT_STUB(__imp__XVoicedGetDirectionalData);
REX_EXPORT_STUB(__imp__XVoicedHeadsetPresent);
REX_EXPORT_STUB(__imp__XVoicedIsActiveProcess);
REX_EXPORT_STUB(__imp__XVoicedSendVPort);
REX_EXPORT_STUB(__imp__XVoicedSubmitPacket);
