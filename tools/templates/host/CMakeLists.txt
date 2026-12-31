# SPDX-License-Identifier: GPL-3.0-or-later
# Hôte commun à tous les jeux recompilés : ce qui ne dépend d'aucun jeu (rendu ngpu_core + plume, présentation, point d'entrée, runtime
# partagé common/, HUD de XAM). Seule liste de ces sources. Deux usages :
#   - projet autonome (tools/recipe_build.py host_prebuilt) : construit une fois, partagé par les jeux, livré dans l'AppImage ;
#   - add_subdirectory depuis tools/templates/game quand la version précompilée manque.
# Produits : libngpu_core.a, libplume.a, libxd_host.a, libxd_xam.a. Les deux dernières se lient en entier (WHOLE_ARCHIVE) : leurs RT_HOOK
# remplacent des fonctions du runtime sans être référencés.
cmake_minimum_required(VERSION 3.25)
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    project(xd_host LANGUAGES C CXX)
    get_filename_component(XD_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../.." ABSOLUTE)
    set(CMAKE_CXX_STANDARD 23)
    set(CMAKE_CXX_STANDARD_REQUIRED ON)
    include(${XD_ROOT}/cmake/xenondash_runtime.cmake)
endif()

add_subdirectory(${XD_ROOT}/ngpu_core ngpu_core)
add_subdirectory(${XD_ROOT}/common xenondash_common)
find_package(Vulkan REQUIRED)

add_library(xd_host STATIC
    ${XD_ROOT}/native_gpu/src/vk_backend.cpp
    ${XD_ROOT}/ngpu_core/third_party/smol-v/smolv.cpp
    ${RUNTIME_SHARE_DIR}/windowed_app_main_sdl.cpp
    ${RUNTIME_SHARE_DIR}/rt_app.cpp)
target_include_directories(xd_host PRIVATE ${XD_ROOT}/native_gpu/src ${XD_ROOT}/ngpu_core/third_party/smol-v)
target_compile_definitions(xd_host PRIVATE RUNTIME_BUILD_CONFIG="$<CONFIG>")
target_link_libraries(xd_host PRIVATE ngpu_core Vulkan::Vulkan runtime::runtime)
runtime_apply_target_settings(xd_host)

set(XD_DASH_SRC ${XD_ROOT}/dashboards/2.0.13604.0/src)
add_library(xd_xam STATIC $<TARGET_OBJECTS:xenondash_common>
    ${XD_ROOT}/native_gpu/src/hud_front.cpp
    ${XD_DASH_SRC}/hud_d3d_trace.cpp ${XD_DASH_SRC}/xam_neutralize.cpp ${XD_DASH_SRC}/kernel_video_output.cpp)
target_include_directories(xd_xam PRIVATE ${XD_ROOT}/native_gpu/profiles ${XD_ROOT}/native_gpu/src ${XD_ROOT}/common/src)
target_link_libraries(xd_xam PRIVATE ngpu_core Vulkan::Vulkan runtime::runtime)
if(TARGET PkgConfig::LIBUSB)   # capteur Kinect : les objets de xenondash_common n'apportent pas ses bibliothèques
    target_link_libraries(xd_xam PUBLIC PkgConfig::LIBUSB)
endif()
runtime_apply_target_settings(xd_xam)
