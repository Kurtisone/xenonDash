// Imports `xam.xex` de Xam_Community.xex recompilé : routés vers XAM recompilé (palier G).
// FICHIER PRODUIT par tools/gen_module_xam_imports.py à partir du code généré (65 imports) : ne pas éditer.
//
// Chaque `__imp__<Nom>` est masqué : dans la DLL du module, l'appel se lie à cette définition (pas à celle de
// l'exécutable ni du runtime) et passe par dash::xamredir::CallModuleImport, qui exécute l'export de XAM recompilé de même
// ordinal.

#include <cstdint>

#include <runtime/ppc/context.h>

#include "dash_xam_redirect.h"

#define MODULE_XAM_IMPORT(name, ordinal)                                                       \
  extern "C" __attribute__((visibility("hidden"))) void __imp__##name(PPCContext& ctx, uint8_t* base) { \
    static dash::xamredir::ModuleImport imp{#name, ordinal};                                    \
    dash::xamredir::CallModuleImport(imp, ctx, base);                                          \
  }

MODULE_XAM_IMPORT(CloseHandle, 1044)
MODULE_XAM_IMPORT(GetTickCount, 1045)
MODULE_XAM_IMPORT(MultiByteToWideChar, 1050)
MODULE_XAM_IMPORT(NetDll_WSACleanup, 2)
MODULE_XAM_IMPORT(NetDll_WSAGetLastError, 27)
MODULE_XAM_IMPORT(NetDll_WSAGetOverlappedResult, 16)
MODULE_XAM_IMPORT(NetDll_WSARecvFrom, 21)
MODULE_XAM_IMPORT(NetDll_WSASendTo, 25)
MODULE_XAM_IMPORT(NetDll_WSAStartup, 1)
MODULE_XAM_IMPORT(NetDll_XNetCleanup, 52)
MODULE_XAM_IMPORT(NetDll_XNetConnect, 65)
MODULE_XAM_IMPORT(NetDll_XNetGetConnectStatus, 66)
MODULE_XAM_IMPORT(NetDll_XNetGetTitleXnAddr, 73)
MODULE_XAM_IMPORT(NetDll_XNetInAddrToXnAddr, 60)
MODULE_XAM_IMPORT(NetDll_XNetRandom, 53)
MODULE_XAM_IMPORT(NetDll_XNetRegisterKey, 55)
MODULE_XAM_IMPORT(NetDll_XNetReplaceKey, 81)
MODULE_XAM_IMPORT(NetDll_XNetStartup, 51)
MODULE_XAM_IMPORT(NetDll_XNetUnregisterInAddr, 63)
MODULE_XAM_IMPORT(NetDll_XNetUnregisterKey, 56)
MODULE_XAM_IMPORT(NetDll_XNetXnAddrToInAddr, 57)
MODULE_XAM_IMPORT(NetDll_XNetXnAddrToMachineId, 64)
MODULE_XAM_IMPORT(NetDll_bind, 11)
MODULE_XAM_IMPORT(NetDll_closesocket, 4)
MODULE_XAM_IMPORT(NetDll_ioctlsocket, 6)
MODULE_XAM_IMPORT(NetDll_socket, 3)
MODULE_XAM_IMPORT(ResetEvent, 1067)
MODULE_XAM_IMPORT(RtlGetLastError, 1006)
MODULE_XAM_IMPORT(RtlSetLastError, 1007)
MODULE_XAM_IMPORT(SetLastError, 1049)
MODULE_XAM_IMPORT(WideCharToMultiByte, 1051)
MODULE_XAM_IMPORT(XGetOverlappedExtendedError, 1082)
MODULE_XAM_IMPORT(XMsgCancelIORequest, 504)
MODULE_XAM_IMPORT(XMsgCompleteIORequest, 501)
MODULE_XAM_IMPORT(XMsgInProcessCall, 500)
MODULE_XAM_IMPORT(XMsgStartIORequest, 503)
MODULE_XAM_IMPORT(XNotifyBroadcast, 654)
MODULE_XAM_IMPORT(XNotifyGetNext, 651)
MODULE_XAM_IMPORT(XNotifyQueueUI, 656)
MODULE_XAM_IMPORT(XamAlloc, 490)
MODULE_XAM_IMPORT(XamAllocSize, 493)
MODULE_XAM_IMPORT(XamEnumerate, 592)
MODULE_XAM_IMPORT(XamFree, 492)
MODULE_XAM_IMPORT(XamGetCurrentTitleId, 463)
MODULE_XAM_IMPORT(XamGetExecutionId, 640)
MODULE_XAM_IMPORT(XamGetLiveHiveValueA, 1800)
MODULE_XAM_IMPORT(XamGetSystemVersion, 642)
MODULE_XAM_IMPORT(XamNotifyCreateListener, 650)
MODULE_XAM_IMPORT(XamPartyLeave, 2813)
MODULE_XAM_IMPORT(XamRegisterSysApp, 587)
MODULE_XAM_IMPORT(XamSendMessageToLoadedApps, 583)
MODULE_XAM_IMPORT(XamTaskCancel, 434)
MODULE_XAM_IMPORT(XamTaskCloseHandle, 433)
MODULE_XAM_IMPORT(XamTaskSchedule, 431)
MODULE_XAM_IMPORT(XamTaskWaitOnCompletion, 436)
MODULE_XAM_IMPORT(XamUnregisterSysApp, 588)
MODULE_XAM_IMPORT(XamUserAreUsersFriends, 531)
MODULE_XAM_IMPORT(XamUserCheckPrivilege, 530)
MODULE_XAM_IMPORT(XamUserGetDeviceContext, 520)
MODULE_XAM_IMPORT(XamUserGetSigninInfo, 551)
MODULE_XAM_IMPORT(XamUserGetXUID, 522)
MODULE_XAM_IMPORT(XamUserInvalidateProfileSetting, 559)
MODULE_XAM_IMPORT(XamUserProfileSync, 543)
MODULE_XAM_IMPORT(XamUserReadProfileSettings, 537)
MODULE_XAM_IMPORT(XamUserWriteProfileSettings, 538)
