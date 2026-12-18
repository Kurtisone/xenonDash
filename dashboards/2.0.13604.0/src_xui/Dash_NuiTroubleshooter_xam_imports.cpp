// Imports `xam.xex` de Dash_NuiTroubleshooter.xex recompilé : routés vers XAM recompilé (palier G).
// FICHIER PRODUIT par tools/gen_module_xam_imports.py à partir du code généré (35 imports) : ne pas éditer.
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

MODULE_XAM_IMPORT(XGetGameRegion, 972)
MODULE_XAM_IMPORT(XMsgInProcessCall, 500)
MODULE_XAM_IMPORT(XMsgStartIORequest, 503)
MODULE_XAM_IMPORT(XMsgStartIORequestEx, 508)
MODULE_XAM_IMPORT(XNotifyDelayUI, 653)
MODULE_XAM_IMPORT(XNotifyGetNext, 651)
MODULE_XAM_IMPORT(XamBuildResourceLocator, 795)
MODULE_XAM_IMPORT(XamCacheFetchFile, 691)
MODULE_XAM_IMPORT(XamCacheStoreFile, 690)
MODULE_XAM_IMPORT(XamContentClose, 602)
MODULE_XAM_IMPORT(XamContentCreateInternal, 625)
MODULE_XAM_IMPORT(XamFormatDateString, 488)
MODULE_XAM_IMPORT(XamFormatTimeString, 487)
MODULE_XAM_IMPORT(XamGetCachedTitleName, 694)
MODULE_XAM_IMPORT(XamGetCurrentTitleId, 463)
MODULE_XAM_IMPORT(XamGetLanguage, 978)
MODULE_XAM_IMPORT(XamGetSystemVersion, 642)
MODULE_XAM_IMPORT(XamLoaderGetCurrentTitleD3DVersion, 1100)
MODULE_XAM_IMPORT(XamNotifyCreateListener, 650)
MODULE_XAM_IMPORT(XamNuiEnableChatMic, 2142)
MODULE_XAM_IMPORT(XamNuiHudGetVersions, 2184)
MODULE_XAM_IMPORT(XamNuiIsChatMicEnabled, 2143)
MODULE_XAM_IMPORT(XamReportKinectSettingsChangedEvent, 2141)
MODULE_XAM_IMPORT(XamUserGetCachedUserFlags, 546)
MODULE_XAM_IMPORT(XamUserGetOnlineCountryFromXUID, 536)
MODULE_XAM_IMPORT(XamUserGetOnlineLanguageFromXUID, 553)
MODULE_XAM_IMPORT(XamUserGetSigninState, 528)
MODULE_XAM_IMPORT(XamUserGetXUID, 522)
MODULE_XAM_IMPORT(XamUserIsGuest, 542)
MODULE_XAM_IMPORT(XamUserReadProfileSettings, 537)
MODULE_XAM_IMPORT(XamUserWriteProfileSettings, 538)
MODULE_XAM_IMPORT(XamVoiceGetMicArrayAudioEx, 1168)
MODULE_XAM_IMPORT(XamVoiceGetMicArrayFilenameDesc, 1190)
MODULE_XAM_IMPORT(XamVoiceGetMicArrayStatus, 792)
MODULE_XAM_IMPORT(XamVoiceGetMicArrayUnderrunStatus, 1166)
