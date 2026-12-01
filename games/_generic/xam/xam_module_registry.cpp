// SPDX-License-Identifier: GPL-3.0-or-later
// XenonDash - modules recompilés de XAM 13604 chargés dans le processus d'un jeu (mode titre, XD_XAM) : xam.xex, son HUD et les modules XUI
// qu'il charge (connexion, clavier, sélecteur de périphérique, Guide Kinect, Kinect Tuner...). Leurs bibliothèques libdash_<nom>.so sont
// construites par dashboards/2.0.13604.0-xam (même runtime que le jeu) et copiées à côté de l'exécutable par tools/recipe_build.py. Chemins
// invités normalisés identiques à ceux du Dashboard (dashboards/2.0.13604.0-xam/generated/dash/module_registry.cpp) : en mode titre XAM
// est chargé par xamdata:\xam.xex et ses modules par xamdata:\flash\<nom> (dash::xamrt::ModulePrefix), qui se normalisent pareil.
// dashnui.xex et dash.nuihub.xex ne sont pas enregistrés : ce sont des modules du Dashboard (le jeu a sa propre bibliothèque NUI).
#include <rex/system/kernel_state.h>

void XdRegisterXamModules(rex::system::KernelState* kernel_state) {
  kernel_state->RegisterRecompiledModule("xam.xex", "xam.xex", "dash_xam");
  kernel_state->RegisterRecompiledModule("hud.xex", "flash/hud.xex", "dash_hud");
  kernel_state->RegisterRecompiledModule("vk.xex", "flash/vk.xex", "dash_vk");
  kernel_state->RegisterRecompiledModule("signin.xex", "flash/signin.xex", "dash_signin");
  kernel_state->RegisterRecompiledModule("createprofile.xex", "flash/createprofile.xex", "dash_createprofile");
  kernel_state->RegisterRecompiledModule("gamerprofile.xex", "flash/gamerprofile.xex", "dash_gamerprofile");
  kernel_state->RegisterRecompiledModule("deviceselector.xex", "flash/deviceselector.xex", "dash_deviceselector");
  kernel_state->RegisterRecompiledModule("ximecore.xex", "flash/ximecore.xex", "dash_ximecore");
  kernel_state->RegisterRecompiledModule("guide.avatarminicreator.xex", "sep/20352400/guide.avatarminicreator.xex",
                                         "dash_Guide_AvatarMiniCreator");
  kernel_state->RegisterRecompiledModule("nuihud.xex", "sep/20352400/nuihud.xex", "dash_nuihud");
  kernel_state->RegisterRecompiledModule("guide.nuitroubleshooter.xex", "sep/20352400/guide.nuitroubleshooter.xex",
                                         "dash_Guide_NuiTroubleshooter");
}
