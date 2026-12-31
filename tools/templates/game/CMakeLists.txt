# SPDX-License-Identifier: GPL-3.0-or-later
# Projet de jeu recompile XenonDash (@NAME@) : gabarit de tools/recipe_build.py, copie dans le cache
# ~/.local/share/xenondash/games/<TitleID>/<cle>/project/. Runtime : cmake/xenondash_runtime.cmake du depot (runtime precompile,
# reconstruit si ses sources ont change) ; boilerplate du codegen dans generated/runtime.cmake (runtime codegen).
cmake_minimum_required(VERSION 3.25)
project(@NAME@ LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(XD_ROOT "@XENONDASH_ROOT@")

include(${XD_ROOT}/cmake/xenondash_runtime.cmake)
include(generated/runtime.cmake)

# Hote du jeu (games/_generic/src)
file(GLOB GAME_SOURCES CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/src/*.cpp ${CMAKE_CURRENT_SOURCE_DIR}/gen/*.cpp)

# Rendu natif (ngpu_core) : aucun plugin GPU. Cache de shaders XenosRecomp compile avec le jeu.
option(XD_NATIVE_GPU "Rendu natif par ngpu_core (zero emulation GPU)" ON)
set(XD_SHADER_CACHE "" CACHE FILEPATH "shader_cache.cpp produit par XenosRecomp (etape shaders)")
if(XD_NATIVE_GPU)
    if(NOT EXISTS "${XD_SHADER_CACHE}")
        message(FATAL_ERROR "XD_NATIVE_GPU : cache de shaders absent (${XD_SHADER_CACHE})")
    endif()
    # Hote commun a tous les jeux (tools/templates/host) : bibliotheques precompilees partagees (tools/recipe_build.py host_prebuilt) si
    # presentes, sinon compile dans ce jeu.
    set(XD_HOST_PREBUILT "" CACHE PATH "Dossier de l'hote commun precompile (vide : le compiler ici)")
    find_package(Vulkan REQUIRED)
    if(XD_HOST_PREBUILT)
        find_package(X11 REQUIRED)
        find_path(NGPU_XXHASH_DIR xxhash.h
            HINTS ${XD_ROOT}/runtime/thirdparty/xxHash ${XD_RUNTIME_STAGE}/include NO_DEFAULT_PATH)
        if(NOT NGPU_XXHASH_DIR)
            find_path(NGPU_XXHASH_DIR xxhash.h REQUIRED)
        endif()
        foreach(_lib plume ngpu_core xd_host xd_xam)
            add_library(${_lib} STATIC IMPORTED)
            set_target_properties(${_lib} PROPERTIES IMPORTED_LOCATION "${XD_HOST_PREBUILT}/lib${_lib}.a")
        endforeach()
        set(_plume ${XD_ROOT}/ngpu_core/third_party/plume)
        set_target_properties(plume PROPERTIES
            INTERFACE_INCLUDE_DIRECTORIES
            "${_plume};${_plume}/contrib/volk;${_plume}/contrib/VulkanMemoryAllocator/include;${Vulkan_INCLUDE_DIRS};${X11_INCLUDE_DIR}"
            INTERFACE_LINK_LIBRARIES "${CMAKE_DL_LIBS};${X11_LIBRARIES}")
        set_target_properties(ngpu_core PROPERTIES
            INTERFACE_INCLUDE_DIRECTORIES "${XD_ROOT}/ngpu_core/src;${NGPU_XXHASH_DIR}"
            INTERFACE_LINK_LIBRARIES plume
            INTERFACE_COMPILE_FEATURES cxx_std_20)
        # meme detection que common/CMakeLists.txt (la cle de l'hote precompile couvre la presence de libusb)
        find_package(PkgConfig QUIET)
        if(PkgConfig_FOUND)
            pkg_check_modules(LIBUSB QUIET IMPORTED_TARGET libusb-1.0)
        endif()
        if(LIBUSB_FOUND)
            set_target_properties(xd_xam PROPERTIES INTERFACE_LINK_LIBRARIES PkgConfig::LIBUSB)
        endif()
        message(STATUS "hote commun precompile : ${XD_HOST_PREBUILT}")
    else()
        add_subdirectory(${XD_ROOT}/tools/templates/host xd_host)
    endif()
    file(GLOB NATIVE_SOURCES CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/native/*.cpp)
    list(APPEND GAME_SOURCES ${NATIVE_SOURCES} ${XD_SHADER_CACHE})
    set_source_files_properties(${XD_SHADER_CACHE} PROPERTIES
        INCLUDE_DIRECTORIES "${XD_ROOT}/ngpu_core/src")
    # Jeu Kinect : shaders de sa bibliotheque NUI traduits a part (etape shaders, native/nui_front.cpp).
    get_filename_component(XD_NUI_SHADER_DIR "${XD_SHADER_CACHE}" DIRECTORY)
    if(EXISTS "${XD_NUI_SHADER_DIR}/nui/nui_shader_cache.cpp")
        set_source_files_properties(${CMAKE_CURRENT_SOURCE_DIR}/native/nui_front.cpp PROPERTIES
            COMPILE_DEFINITIONS XD_NUI_SHADERS=1 INCLUDE_DIRECTORIES "${XD_NUI_SHADER_DIR}/nui"
            OBJECT_DEPENDS "${XD_NUI_SHADER_DIR}/nui/nui_shader_cache.cpp")
    endif()
endif()

add_executable(@NAME@ ${GAME_SOURCES})

if(XD_NATIVE_GPU)
    runtime_setup_target(@NAME@ NO_ENTRY_SOURCES)     # point d'entree et RuntimeApp : dans xd_host
    target_compile_definitions(@NAME@ PRIVATE XD_NATIVE_GPU=1)
    target_include_directories(@NAME@ PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/native ${CMAKE_CURRENT_BINARY_DIR}/gen ${CMAKE_CURRENT_SOURCE_DIR}/gen
        ${XD_ROOT}/native_gpu/src ${XD_ROOT}/ngpu_core/third_party/smol-v)
    target_link_libraries(@NAME@ PRIVATE $<LINK_LIBRARY:WHOLE_ARCHIVE,xd_host> ngpu_core Vulkan::Vulkan)
else()
    runtime_setup_target(@NAME@ GPU_PLUGINS xenos)
endif()

# Code recompile (partitions generees) : -O2 sans vectorisation ni deroulage de boucles. Mesure 15/12 : -12,6 % de CPU de compilation sur
# Kinect Adventures! (2974 -> 2600 s), -10 a -26 % sur 3 fichiers isoles ; code PPC lineaire (sauts, pas de boucles), semantique et virgule flottante inchangees.
# Le dernier -O l'emporte sur le -O3 de CMAKE_CXX_FLAGS_RELEASE. XD_RECOMP_O3=ON : ancien reglage.
option(XD_RECOMP_O3 "Code recompile en -O3 avec vectorisation (plus lent a compiler)" OFF)
if(NOT XD_RECOMP_O3 AND TARGET @NAME@_recomp)
    target_compile_options(@NAME@_recomp PRIVATE -O2 -fno-vectorize -fno-slp-vectorize -fno-unroll-loops)
endif()

# En-tete precompile limite aux en-tetes <...> de @NAME@_pch.h (memes chemins d'un dossier de cache a l'autre : ccache reprend les
# objets d'une construction precedente) ; les #define propres au jeu restent lus par chaque fichier, aucun en-tete du runtime n'en depend.
if(TARGET @NAME@_recomp)
    file(STRINGS ${CMAKE_CURRENT_SOURCE_DIR}/@OUT@/@NAME@_pch.h XD_PCH_HEADERS REGEX "^#include <")
    list(FILTER XD_PCH_HEADERS EXCLUDE REGEX "tracy/")
    list(TRANSFORM XD_PCH_HEADERS REPLACE "^#include (<[^>]+>).*" "\\1")
    set_target_properties(@NAME@_recomp PROPERTIES PRECOMPILE_HEADERS "${XD_PCH_HEADERS}")
endif()

# XD_XAM : XAM 13604 recompile charge dans le processus du jeu (mode titre, common/src/dash_xam_host.h). Le runtime partage des Dashboards
# (common/ : accroches du noyau, capteur Kinect, redirection des imports xam.xex), le HUD de XAM en rendu natif (hud_front.cpp), les
# fonctions de l'executable appelees par les modules recompiles (libdash_*.so, poses a cote de l'executable) et le routage des imports
# xam.xex du jeu (xam/title_xam_imports.cpp, produit par tools/gen_title_xam_imports.py).
option(XD_XAM "Heberger XAM 13604 recompile (mode titre)" OFF)
if(XD_XAM)
    if(NOT XD_NATIVE_GPU)
        message(FATAL_ERROR "XD_XAM exige XD_NATIVE_GPU (le HUD de XAM est compose par la facade native)")
    endif()
    file(GLOB XAM_SOURCES CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/xam/*.cpp)
    target_sources(@NAME@ PRIVATE ${XAM_SOURCES})
    target_include_directories(@NAME@ PRIVATE ${XD_ROOT}/native_gpu/profiles ${XD_ROOT}/common/src)
    target_link_libraries(@NAME@ PRIVATE $<LINK_LIBRARY:WHOLE_ARCHIVE,xd_xam>)
    target_compile_definitions(@NAME@ PRIVATE XD_XAM=1)
    # Les modules recompiles (dlopen) appellent des fonctions de l'executable (hudd3d_call, xam_skip_device_auth...).
    set_target_properties(@NAME@ PROPERTIES ENABLE_EXPORTS ON)
endif()

# libruntime.so a cote de l'executable (RUNPATH $ORIGIN : l'hote ne cherche qu'a cote de lui).
xd_runtime_beside(@NAME@)
