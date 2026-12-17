// libdash_avatar.so : AvatarEditor.xex (titre 584D07D1) recompilé, chargé EN PROCESSUS à la place de dash.xex (swap de titre,
// common/src/dash_title_swap.cpp). Le code vient du codegen du projet avatar/ (mode exécutable) ; ce fichier le présente au runtime
// comme un module recompilé (KernelState::LoadUserModule : ReXModule_Register / ReXModule_GetImageInfo).
#include <rex/image_info.h>
#include <rex/system/function_dispatcher.h>

#include "avatar_init.h"

void avatar_RegisterFunctions(rex::runtime::IModuleRegistrar* registrar);  // avatar_register.cpp (codegen)

namespace ngpu {
void ResetTitle();  // façade D3D de l'éditeur (native_gpu/, profil avatar13604, liée dans cette bibliothèque)
}

#define XD_EXPORT extern "C" __attribute__((visibility("default")))

XD_EXPORT void ReXModule_Register(rex::runtime::IModuleRegistrar* registrar) { avatar_RegisterFunctions(registrar); }

XD_EXPORT const rex::PPCImageInfo* ReXModule_GetImageInfo() { return &avatar_PPCImageConfig; }

// Fin de titre côté rendu : détruit le noyau de rendu de CETTE façade (celle de l'exécutable est celle du Dashboard).
XD_EXPORT void XdAvatar_ResetTitle() { ngpu::ResetTitle(); }
