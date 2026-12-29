# xenondash_common : code partagé par tous les Dashboards (profil, GPD/succès, entrées, audio silencieux,
# interfaces XAM ImGui, montage de la flash, stubs noyau).
#
# Bibliothèque OBJECT (et non STATIC) : les RT_HOOK(__imp__Xxx, ...) remplacent des fonctions du runtime à
# l'édition de liens, sans être référencés ; dans une archive statique le linker écarterait ces objets.
# Les fichiers objets sont donc ajoutés directement à l'exécutable de chaque version.

add_library(xenondash_common OBJECT
    src/dash_app_base.cpp
    src/dash_profile.cpp
    src/dash_user.cpp
    src/dash_achievements.cpp
    src/dash_content.cpp
    src/dash_export.cpp
    src/dash_disc.cpp
    src/dash_launch.cpp
    src/dash_session.cpp
    src/dash_title_swap.cpp
    src/dash_library.cpp
    src/dash_xam_runtime.cpp
    src/dash_flash_patch.cpp
    src/dash_xam_host.cpp
    src/dash_xam_redirect.cpp
    src/dash_xam_hud_ui.cpp
    src/dash_game_options.cpp
    src/dash_parental.cpp
    src/dash_i18n.cpp
    src/kernel_stubs.cpp
    src/kernel_timers.cpp
    src/xam_kernel_stubs.cpp
    src/xam_strings.cpp
    src/dash_guide.cpp
    src/dash_guide_actions.cpp
    src/kernel_audio_guard.cpp
    src/kernel_ob.cpp
    src/kernel_usbmass.cpp
    src/kernel_event_guard.cpp
    src/kernel_random.cpp
    src/kernel_rtl.cpp
    src/kernel_stfs.cpp
    src/kernel_md5.cpp
    src/kernel_localkey.cpp
    src/kernel_xconfig.cpp
    src/kernel_obfuscate.cpp
    src/kernel_video.cpp
    src/kernel_xinputd.cpp
    src/kernel_kinect.cpp
    src/kernel_nui_imports.cpp
    src/dash_test_pads.cpp
    src/crash_trace.cpp
)
# Pilote hôte du capteur Kinect (libusb) : sans libusb-1.0 (pkg-config) le HLE se compile sans matériel (capteur toujours absent).
find_package(PkgConfig QUIET)
if(PkgConfig_FOUND)
  pkg_check_modules(LIBUSB QUIET IMPORTED_TARGET GLOBAL libusb-1.0)
endif()
if(LIBUSB_FOUND)
  target_sources(xenondash_common PRIVATE src/kinect/kinect_host.cpp)
  target_compile_definitions(xenondash_common PUBLIC DASH_HAVE_LIBUSB=1)
  target_link_libraries(xenondash_common PUBLIC PkgConfig::LIBUSB)
else()
  message(STATUS "xenondash_common : libusb-1.0 introuvable, HLE du capteur Kinect sans matériel")
endif()
target_include_directories(xenondash_common PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
# libmspack (lzxd, lié dans libruntime) : décodeur LZX persistant des LDI* (xam_kernel_stubs.cpp).
target_include_directories(xenondash_common PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../runtime/thirdparty/libmspack/libmspack/mspack)
# Racine de XenonDash (tools/recipe_build.py, moteur de recettes) ; XENONDASH_ROOT dans l'environnement la remplace.
get_filename_component(XENONDASH_ROOT_DIR ${CMAKE_CURRENT_SOURCE_DIR}/.. ABSOLUTE)
target_compile_definitions(xenondash_common PRIVATE XENONDASH_ROOT_DIR="${XENONDASH_ROOT_DIR}")
target_compile_features(xenondash_common PUBLIC cxx_std_23)
target_link_libraries(xenondash_common PUBLIC runtime::runtime)
runtime_apply_target_settings(xenondash_common)
