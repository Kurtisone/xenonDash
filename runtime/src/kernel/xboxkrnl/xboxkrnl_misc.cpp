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

// Disable warnings about unused parameters for kernel functions
#pragma GCC diagnostic ignored "-Wunused-parameter"

#include <atomic>
#include <cstring>
#include <map>
#include <mutex>

#include <runtime/kernel/xboxkrnl/private.h>
#include <runtime/logging.h>
#include <runtime/hook.h>
#include <runtime/types.h>
#include <runtime/system/kernel_state.h>
#include <runtime/system/xthread.h>
#include <runtime/system/xtypes.h>

namespace runtime::kernel::xboxkrnl {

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
    RTKRNL_INFO("NicXmit : paquet abandonné (lien absent), len={} paquet={:08X}", length, packet);
  }
  auto* ks = RT_KERNEL_STATE();
  const u32 done = g_nic_xmit_done;
  const u32 context = g_nic_context;
  if (done) {
    ks->QueueDeferred([ks, done, context, packet]() {
      auto* thread = runtime::system::XThread::GetCurrentThread();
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

}  // namespace runtime::kernel::xboxkrnl

RT_EXPORT(__imp__KeEnableFpuExceptions, runtime::kernel::xboxkrnl::KeEnableFpuExceptions_entry)

RT_EXPORT_STUB(__imp__ExSetBetaFeaturesEnabled);
RT_EXPORT_STUB(__imp__ExIsBetaFeatureEnabled);
// Aucune animation de démarrage : retour ignoré par les 2 sites de XAM.
RT_EXPORT_NOEFFECT(__imp__AniBlockOnAnimation, 0);
RT_EXPORT_STUB_RETURN(__imp__AniTerminateAnimation, 0);
RT_EXPORT_STUB_RETURN(__imp__AniSetLogo, 0);
RT_EXPORT_STUB_RETURN(__imp__AniStartBootAnimation, 0);
RT_EXPORT_STUB_RETURN(__imp__EtxConsumerDisableEventType, 0);
// Aucun consommateur de journal d'événements ; sites 81B3B898/81B3B680 : `blt` = échec, 0 = succès.
RT_EXPORT_NOEFFECT(__imp__EtxConsumerEnableEventType, 0);
RT_EXPORT_STUB(__imp__EtxConsumerProcessLogs);
RT_EXPORT_STUB(__imp__EtxConsumerRegister);
RT_EXPORT_STUB(__imp__EtxConsumerUnregister);
RT_EXPORT_STUB(__imp__EtxProducerLog);
RT_EXPORT_STUB(__imp__EtxProducerLogV);
RT_EXPORT_STUB_RETURN(__imp__EtxProducerRegister, 0);
RT_EXPORT_STUB_RETURN(__imp__EtxProducerUnregister, 0);
RT_EXPORT_NOEFFECT(__imp__EtxConsumerFlushBuffers, 0);
RT_EXPORT_STUB(__imp__EtxProducerLogXwpp);
RT_EXPORT_STUB(__imp__EtxProducerLogXwppV);
RT_EXPORT_STUB(__imp__EtxBufferRegister);
RT_EXPORT_STUB(__imp__EtxBufferUnregister);
RT_EXPORT_STUB(__imp__KeEnablePPUPerformanceMonitor);
RT_EXPORT_STUB_RETURN(__imp__KeEnterUserMode, 0);
RT_EXPORT_STUB(__imp__KeLeaveUserMode);
RT_EXPORT_STUB(__imp__KeCreateUserMode);
RT_EXPORT_STUB(__imp__KeDeleteUserMode);
RT_EXPORT_STUB(__imp__KeEnablePFMInterrupt);
RT_EXPORT_STUB(__imp__KeDisablePFMInterrupt);
RT_EXPORT_STUB(__imp__KeSetProfilerISR);
RT_EXPORT_STUB(__imp__KeGetVidInfo);
RT_EXPORT_STUB(__imp__KeExecuteOnProtectedStack);
RT_EXPORT_STUB(__imp__EmaExecute);
RT_EXPORT_STUB(__imp__ExRegisterThreadNotification);
RT_EXPORT_STUB(__imp__ExTerminateTitleProcess);
RT_EXPORT_STUB(__imp__ExFreeDebugPool);
RT_EXPORT_STUB(__imp__ExReadModifyWriteXConfigSettingUlong);
RT_EXPORT_STUB(__imp__ExRegisterXConfigNotification);
RT_EXPORT_STUB(__imp__ExCancelAlarm);
RT_EXPORT_STUB(__imp__ExInitializeAlarm);
RT_EXPORT_STUB(__imp__ExSetAlarm);
RT_EXPORT_STUB(__imp__KeBlowFuses);
RT_EXPORT_STUB(__imp__KeGetPMWRegister);
RT_EXPORT_STUB(__imp__KeGetPRVRegister);
RT_EXPORT_STUB(__imp__KeGetSocRegister);
RT_EXPORT_STUB(__imp__KeGetSpecialPurposeRegister);
RT_EXPORT_STUB(__imp__KeSetPMWRegister);
RT_EXPORT_STUB(__imp__KeSetPowerMode);
RT_EXPORT_STUB(__imp__KeSetPRVRegister);
RT_EXPORT_STUB(__imp__KeSetSocRegister);
RT_EXPORT_STUB(__imp__KeSetSpecialPurposeRegister);
RT_EXPORT_STUB(__imp__KeCallAndBlockOnDpcRoutine);
RT_EXPORT_STUB(__imp__KeCallAndWaitForDpcRoutine);
RT_EXPORT_STUB(__imp__KeSetPageRelocationCallback);
RT_EXPORT_STUB(__imp__KeRegisterSwapNotification);

RT_EXPORT_STUB(__imp__DetroitDeviceRequest);
RT_EXPORT_STUB(__imp__IptvGetAesCtrTransform);
RT_EXPORT_STUB(__imp__IptvGetSessionKeyHash);
RT_EXPORT_STUB(__imp__IptvSetBoundaryKey);
RT_EXPORT_STUB(__imp__IptvSetSessionKey);
RT_EXPORT_STUB(__imp__IptvVerifyOmac1Signature);
RT_EXPORT_STUB(__imp__McaDeviceRequest);
RT_EXPORT_STUB(__imp__MicDeviceRequest);
RT_EXPORT_STUB(__imp__MtpdBeginTransaction);
RT_EXPORT_STUB(__imp__MtpdCancelTransaction);
RT_EXPORT_STUB(__imp__MtpdEndTransaction);
RT_EXPORT_STUB(__imp__MtpdGetCurrentDevices);
RT_EXPORT_STUB(__imp__MtpdReadData);
RT_EXPORT_STUB(__imp__MtpdReadEvent);
RT_EXPORT_STUB(__imp__MtpdResetDevice);
RT_EXPORT_STUB(__imp__MtpdSendData);
RT_EXPORT_STUB(__imp__MtpdVerifyProximity);
RT_EXPORT(__imp__NicAttach, runtime::kernel::xboxkrnl::NicAttach_entry)
RT_EXPORT(__imp__NicDetach, runtime::kernel::xboxkrnl::NicDetach_entry)
RT_EXPORT(__imp__NicFlushXmitQueue, runtime::kernel::xboxkrnl::NicFlushXmitQueue_entry)
RT_EXPORT(__imp__NicGetLinkState, runtime::kernel::xboxkrnl::NicGetLinkState_entry)
RT_EXPORT(__imp__NicGetOpt, runtime::kernel::xboxkrnl::NicGetOpt_entry)
RT_EXPORT(__imp__NicGetStats, runtime::kernel::xboxkrnl::NicGetStats_entry)
RT_EXPORT_STUB(__imp__NicRegisterDevice);
RT_EXPORT(__imp__NicSetOpt, runtime::kernel::xboxkrnl::NicSetOpt_entry)
RT_EXPORT(__imp__NicSetUnicastAddress, runtime::kernel::xboxkrnl::NicSetUnicastAddress_entry)
RT_EXPORT_STUB(__imp__NicShutdown);
RT_EXPORT_STUB(__imp__NicUnregisterDevice);
RT_EXPORT(__imp__NicUpdateMcastMembership, runtime::kernel::xboxkrnl::NicUpdateMcastMembership_entry)
RT_EXPORT(__imp__NicXmit, runtime::kernel::xboxkrnl::NicXmit_entry)
RT_EXPORT_STUB(__imp__NomnilGetExtension);
RT_EXPORT_STUB(__imp__NomnilSetLed);
RT_EXPORT_STUB(__imp__NomnilStartCloseDevice);
RT_EXPORT_STUB(__imp__NullCableRequest);
RT_EXPORT(__imp__PsCamDeviceRequest, runtime::kernel::xboxkrnl::PsCamDeviceRequest_entry)
RT_EXPORT_STUB(__imp__RmcDeviceRequest);
RT_EXPORT_STUB(__imp__TidDeviceRequest);
RT_EXPORT_STUB(__imp__TitleDeviceAuthRequest);
RT_EXPORT_STUB(__imp__UsbdAddDeviceComplete);
RT_EXPORT_STUB(__imp__UsbdCallAndBlockOnDpcRoutine);
RT_EXPORT_STUB(__imp__UsbdCancelAsyncTransfer);
RT_EXPORT_STUB(__imp__UsbdCancelTimer);
RT_EXPORT_STUB(__imp__UsbdEnableDisableRootHubPort);
RT_EXPORT_STUB(__imp__UsbdGetDeviceDescriptor);
RT_EXPORT_STUB(__imp__UsbdGetDeviceRootPortType);
RT_EXPORT_STUB(__imp__UsbdGetDeviceSpeed);
RT_EXPORT_STUB(__imp__UsbdGetDeviceTopology);
RT_EXPORT_STUB(__imp__UsbdGetEndpointDescriptor);
RT_EXPORT_STUB(__imp__UsbdGetNatalHardwareVersion);
RT_EXPORT_STUB(__imp__UsbdGetNatalHub);
RT_EXPORT_STUB(__imp__UsbdGetPortDeviceNode);
RT_EXPORT_STUB(__imp__UsbdGetRequiredDrivers);
RT_EXPORT_STUB(__imp__UsbdGetRootHubDeviceNode);
RT_EXPORT_STUB(__imp__UsbdIsDeviceAuthenticated);
RT_EXPORT_STUB(__imp__UsbdNatalHubRegisterNotificationCallback);
RT_EXPORT_STUB(__imp__UsbdOpenDefaultEndpoint);
RT_EXPORT_STUB(__imp__UsbdOpenEndpoint);
RT_EXPORT_STUB(__imp__UsbdQueueAsyncTransfer);
RT_EXPORT_STUB(__imp__UsbdQueueCloseDefaultEndpoint);
RT_EXPORT_STUB(__imp__UsbdQueueCloseEndpoint);
RT_EXPORT_STUB(__imp__UsbdQueueIsochTransfer);
RT_EXPORT_STUB(__imp__UsbdRegisterDriverObject);
RT_EXPORT_STUB(__imp__UsbdRemoveDeviceComplete);
RT_EXPORT_STUB(__imp__UsbdResetDevice);
RT_EXPORT_STUB(__imp__UsbdResetEndpoint);
RT_EXPORT_STUB(__imp__UsbdSetTimer);
RT_EXPORT_STUB(__imp__UsbdTitleDriverResetAllUnrecognizedPorts);
RT_EXPORT_STUB(__imp__UsbdTitleDriverSetUnrecognizedPort);
RT_EXPORT_STUB(__imp__UsbdUnregisterDriverObject);
RT_EXPORT_STUB(__imp__VeSetHandlers);
RT_EXPORT_STUB(__imp__VgcHandler_SetHandlers);
RT_EXPORT_STUB(__imp__VvcHandlerCancelTransfers);
RT_EXPORT_STUB(__imp__VvcHandlerRetrieveVoiceExtension);
RT_EXPORT_STUB(__imp__WifiBeginAuthentication);
RT_EXPORT_STUB(__imp__WifiCalculateRegulatoryDomain);
RT_EXPORT_STUB(__imp__WifiChannelToFrequency);
RT_EXPORT_STUB(__imp__WifiCheckCounterMeasures);
RT_EXPORT_STUB(__imp__WifiChooseAuthenCipherSetFromBSSID);
RT_EXPORT_STUB(__imp__WifiCompleteAuthentication);
RT_EXPORT_STUB(__imp__WifiDeduceNetworkType);
RT_EXPORT_STUB(__imp__WifiGetAssociationIE);
RT_EXPORT_STUB(__imp__WifiOnMICError);
RT_EXPORT_STUB(__imp__WifiPrepareAuthenticationContext);
RT_EXPORT_STUB(__imp__WifiRecvEAPOLPacket);
RT_EXPORT_STUB(__imp__WifiSelectAdHocChannel);
RT_EXPORT_STUB(__imp__XVoicedActivate);
RT_EXPORT_NOEFFECT(__imp__XVoicedClose, 0);  // aucun casque vocal ouvert
RT_EXPORT_STUB(__imp__XVoicedGetBatteryStatus);
RT_EXPORT_STUB(__imp__XVoicedGetDirectionalData);
RT_EXPORT_STUB(__imp__XVoicedHeadsetPresent);
RT_EXPORT_STUB(__imp__XVoicedIsActiveProcess);
RT_EXPORT_STUB(__imp__XVoicedSendVPort);
RT_EXPORT_STUB(__imp__XVoicedSubmitPacket);
