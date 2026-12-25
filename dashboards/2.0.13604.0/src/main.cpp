// dash - Runtime Recompiled Project

#include <cstdlib>
#include <string>

#include "dash_title_swap.h"

#include "generated/dash/dash_init.h"

#include "app.h"

// Seule variante du Dashboard Kinect (l'ancienne variante sans XAM a été supprimée le 2026-11-26) : XAM recompilé, son HUD
// et ses profils sont toujours actifs. Sans ces deux variables, le binaire retombait sur la couche XAM émulée du runtime. Une
// valeur déjà posée reste prioritaire (DASH_XAM_MODULE=1 : module chargé sans son point d'entrée). Elles ne sont lues
// qu'après main (DashAppBase::OnPreSetup et suivants).
[[maybe_unused]] static const bool g_xam_defaults = [] {
  setenv("DASH_XAM_MODULE", "2", 0);
  setenv("DASH_PROFILE_MODE", "xam", 0);
  // Éditeur d'avatar chargé en processus (swap de titre, actif par défaut) : ses imports propres sont servis par XAM recompilé, comme dans l'exécutable
  // avatar (dashboards/2.0.13604.0/avatar/src/main.cpp). La liste n'est lue qu'au chargement de XAM, donc posée dès le démarrage.
  if (dash::titleswap::Enabled()) {
    std::string list =
        "XamAvatarBeginEnumAssets,XamAvatarEnumAssets,XamAvatarEndEnumAssets,XamAvatarGetAssetBinary,XamAvatarGetAssetIcon,"
        "XamAvatarGetInstalledAssetPackageDescription,XamAvatarSetManifest,XamUserCreateAvatarAssetEnumerator,"
        "XamUserValidateAvatarManifest,XamPngDecode,XamPngEncodeEx,XamWriteGamerTile,XamWriteGamerTileEx,XamWriteTile,XamUserProfileSync";
    if (const char* e = std::getenv("DASH_XAM_REDIRECT"); e && *e) list = std::string(e) + "," + list;
    setenv("DASH_XAM_REDIRECT", list.c_str(), 1);
  }
  return true;
}();

RT_DEFINE_APP(dash, DashApp::Create)
