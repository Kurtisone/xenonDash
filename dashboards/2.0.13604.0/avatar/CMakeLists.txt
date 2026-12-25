# avatar 2.0.13604.0 : AvatarEditor.xex (titre 584D07D1) comme second exécutable du Dashboard Kinect. Même runtime (common/), même
# rendu natif (native_gpu/ profil avatar13604, même D3D que dash.xex) et mêmes modules XAM/HUD recompilés que dashboards/2.0.13604.0
# (bibliothèques libdash_*.so posées à côté de l'exécutable, voir src/module_registry.cpp). Prototype de phase 1.
#
# Le boilerplate du runtime est dans generated/runtime.cmake (écrit par `runtime codegen avatar_manifest.toml`).
cmake_minimum_required(VERSION 3.25)
project(avatar LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Runtime du dépôt (runtime/), comme dashboards/2.0.13604.0/CMakeLists.txt.
include(${CMAKE_CURRENT_SOURCE_DIR}/../../../cmake/xenondash_runtime.cmake)
include(generated/runtime.cmake)

# Le registre des modules est celui du Dashboard (src/module_registry.cpp), pas celui du codegen (vide : aucun [[modules]]).
list(FILTER RUNTIME_ENTRYPOINT_GENERATED_SOURCES EXCLUDE REGEX "module_registry\\.cpp$")

add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../../../common xenondash_common)

# Imports xam.xex de l'éditeur sans accroche de common/ : routage vers XAM recompilé, comme ceux de dash.xex. Sans lui ils restent au HLE
# du runtime, qui écrit ailleurs que là où XAM lit (tenues et réglages du titre perdus au retour dans l'éditeur).
find_package(Python3 REQUIRED COMPONENTS Interpreter)
set(XD_AVATAR_IMPORTS ${CMAKE_CURRENT_BINARY_DIR}/avatar_xam_imports.cpp)
file(GLOB XD_AVATAR_GENERATED CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/generated/avatar/*.cpp
     ${CMAKE_CURRENT_SOURCE_DIR}/generated/avatar/*.h)
add_custom_command(
    OUTPUT ${XD_AVATAR_IMPORTS}
    COMMAND Python3::Interpreter ${CMAKE_CURRENT_SOURCE_DIR}/../../../tools/gen_title_xam_imports.py
            ${CMAKE_CURRENT_SOURCE_DIR}/generated/avatar ${XD_AVATAR_IMPORTS} --dashboard ${CMAKE_CURRENT_SOURCE_DIR}/xam_hle.txt
    DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/../../../tools/gen_title_xam_imports.py ${CMAKE_CURRENT_SOURCE_DIR}/xam_hle.txt
            ${XD_AVATAR_GENERATED}
    VERBATIM)

# Sources partagées avec le Dashboard (sans rapport avec dash.xex : noyau vidéo, accroches de XAM, trace du HUD) ; pas dash_font_patch.cpp.
set(DASH_SRC ${CMAKE_CURRENT_SOURCE_DIR}/../src)
add_executable(avatar
    src/main.cpp src/module_registry.cpp ${XD_AVATAR_IMPORTS}
    ${DASH_SRC}/kernel_video_output.cpp ${DASH_SRC}/hud_d3d_trace.cpp ${DASH_SRC}/xam_neutralize.cpp)
target_include_directories(avatar PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(avatar PRIVATE xenondash_common)

set(NGPU_PROFILE avatar13604 CACHE STRING "Version du D3D invité (native_gpu/CMakeLists.txt)" FORCE)
set(NGPU_HUD ON CACHE BOOL "Facade du HUD de XAM" FORCE)
add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../../../native_gpu xenondash_native_gpu)
target_link_libraries(avatar PRIVATE xenondash_native_gpu)
target_compile_definitions(avatar PRIVATE DASH_NATIVE_GPU=1)
# Les modules (dlopen) appellent des fonctions de l'exécutable (hudd3d_call, xam_skip_device_auth...).
set_target_properties(avatar PROPERTIES ENABLE_EXPORTS ON)
runtime_setup_target(avatar)
xd_runtime_beside(avatar)
