# native_gpu : rendu natif au niveau D3D (remplace l'emulation du GPU Xenos). Voir docs/ngpu_core.md.
# Bibliotheque OBJECT (symboles forts qui remplacent les alias faibles `sub_XXXXXXXX` du code genere).
# Inclue seulement avec l'option DASH_NATIVE_GPU=ON du projet de la version (desactivee par defaut).
#
# NGPU_CORE (defaut ON) : facade D3D 6770 sur le noyau de rendu commun ngpu_core (front6770.cpp ; rendu plume/Vulkan de Skate1Native).
# NGPU_CORE=OFF : ancien backend Vulkan maison (hooks_draw.cpp, conserve comme second oracle).

option(NGPU_CORE "Facade 6770 sur le noyau ngpu_core (OFF : ancien backend vk_backend)" ON)

# NGPU_PROFILE : XDK D3D liee dans le Dashboard (defini par le CMakeLists de la version avant add_subdirectory ; defaut 6770).
#   6770  : D3D 2.0.6132, crochets d'adresses fixes (front6770.cpp, hooks_frame.cpp), entrees de trace d3d6770_entries.inc.
#   13604 : D3D 2.0.20158, facade front_profile.cpp pilotee par profiles/dash13604.h (adresses retrouvees par tools/d3d_match.py).
#   avatar13604 : meme D3D lie dans AvatarEditor.xex (profiles/avatar13604.h).
#   biometric13604 : meme D3D lie dans BiometricSetup.xex (profiles/biometric13604.h).
set(NGPU_PROFILE "6770" CACHE STRING "Version du D3D invite : 6770 ou 13604")
if(NGPU_PROFILE STREQUAL "13604" OR NGPU_PROFILE STREQUAL "avatar13604" OR NGPU_PROFILE STREQUAL "biometric13604")
  set(NGPU_CORE ON)
  if(NGPU_PROFILE STREQUAL "avatar13604")
    # AvatarEditor.xex 13604 (titre 584D07D1) : meme bibliotheque D3D que dash.xex, autres adresses (profiles/avatar13604.h).
    set(NGPU_PROFILE_FILE avatar13604.h)
    set(NGPU_ENTRIES_FILE avatar13604_entries.inc)
  elseif(NGPU_PROFILE STREQUAL "biometric13604")
    # BiometricSetup.xex 13604 (titre 584D07D7) : idem, avec le runtime NUI lie dans le titre.
    set(NGPU_PROFILE_FILE biometric13604.h)
    set(NGPU_ENTRIES_FILE biometric13604_entries.inc)
  else()
    set(NGPU_PROFILE_FILE dash13604.h)
    set(NGPU_ENTRIES_FILE d3d13604_entries.inc)
  endif()
  set(NGPU_SOURCES src/d3d_trace.cpp src/null_gpu.cpp src/vk_backend.cpp src/front_profile.cpp src/pm4_diag.cpp
                   src/dash_guide_front.cpp)
  # NGPU_HUD (defini par le projet avec XAM recompile) : facade du HUD de XAM (D3D 2099), crochets appeles par dash_xam (palier N2).
  option(NGPU_HUD "Facade du HUD de XAM recompile (hud_front.cpp)" OFF)
  if(NGPU_HUD)
    list(APPEND NGPU_SOURCES src/hud_front.cpp)
  endif()
else()
  set(NGPU_PROFILE_FILE dash6770.h)
  set(NGPU_ENTRIES_FILE d3d6770_entries.inc)
  set(NGPU_SOURCES src/d3d_trace.cpp src/null_gpu.cpp src/vk_backend.cpp src/hooks_frame.cpp)
  if(NGPU_CORE)
    list(APPEND NGPU_SOURCES src/front6770.cpp)
  else()
    list(APPEND NGPU_SOURCES src/hooks_draw.cpp src/guest_tex.cpp)
  endif()
endif()
add_library(xenondash_native_gpu OBJECT ${NGPU_SOURCES})
target_include_directories(xenondash_native_gpu PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/profiles)
target_compile_definitions(xenondash_native_gpu PRIVATE NGPU_PROFILE_HEADER="${NGPU_PROFILE_FILE}" NGPU_ENTRIES_FILE="${NGPU_ENTRIES_FILE}")
find_package(Vulkan REQUIRED)
target_include_directories(xenondash_native_gpu PRIVATE ${Vulkan_INCLUDE_DIRS})
target_link_libraries(xenondash_native_gpu PUBLIC Vulkan::Vulkan)
target_include_directories(xenondash_native_gpu PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
# La lame Guide (common/src/dash_guide.h) est composee par la presentation : ce module a besoin de
# son en-tete, pas de son implementation (liee par xenondash_common).
target_include_directories(xenondash_native_gpu PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../common/src)
target_compile_features(xenondash_native_gpu PUBLIC cxx_std_23)
target_link_libraries(xenondash_native_gpu PUBLIC runtime::runtime)
if(NGPU_CORE)
  if(NOT TARGET ngpu_core)
    add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../ngpu_core ngpu_core)
  endif()
  target_link_libraries(xenondash_native_gpu PUBLIC ngpu_core)
  target_compile_definitions(xenondash_native_gpu PUBLIC NGPU_CORE_FRONT=1)
endif()
runtime_apply_target_settings(xenondash_native_gpu)

# NGPU_AVATAR_MODULE : façade D3D de l'éditeur d'avatar (profil avatar13604) pour la bibliothèque libdash_avatar.so, chargée EN PROCESSUS à la
# place de dash.xex (swap de titre, common/src/dash_title_swap.cpp). Seuls les fichiers qui dépendent des adresses du titre sont recompilés
# (crochets sub_<adresse>, entrées de trace, GPU nul) ; le reste (vk_backend, HUD, Guide) reste dans l'exécutable, résolu à l'exécution.
# Chaque façade détruit son noyau de rendu à ResetTitle : une seule est active à la fois.
option(NGPU_AVATAR_MODULE "Façade avatar13604 compilée pour libdash_avatar.so" OFF)
if(NGPU_AVATAR_MODULE AND NGPU_PROFILE STREQUAL "13604")
  add_library(xenondash_native_gpu_avatar OBJECT src/d3d_trace.cpp src/null_gpu.cpp src/front_profile.cpp)
  target_include_directories(xenondash_native_gpu_avatar PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/profiles)
  target_compile_definitions(xenondash_native_gpu_avatar PRIVATE NGPU_PROFILE_HEADER="avatar13604.h" NGPU_ENTRIES_FILE="avatar13604_entries.inc")
  target_include_directories(xenondash_native_gpu_avatar PRIVATE ${Vulkan_INCLUDE_DIRS})
  target_include_directories(xenondash_native_gpu_avatar PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
  target_include_directories(xenondash_native_gpu_avatar PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../common/src)
  target_compile_features(xenondash_native_gpu_avatar PUBLIC cxx_std_23)
  target_link_libraries(xenondash_native_gpu_avatar PUBLIC Vulkan::Vulkan runtime::runtime ngpu_core)
  target_compile_definitions(xenondash_native_gpu_avatar PUBLIC NGPU_CORE_FRONT=1)
  set_target_properties(xenondash_native_gpu_avatar PROPERTIES POSITION_INDEPENDENT_CODE ON)
  runtime_apply_target_settings(xenondash_native_gpu_avatar)
endif()
