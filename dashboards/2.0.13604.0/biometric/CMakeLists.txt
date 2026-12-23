# biometric 2.0.13604.0 : BiometricSetup.xex (titre 584D07D7, « Kinect ID » du Kinect Hub) comme troisième exécutable du Dashboard Kinect,
# sur le modèle de l'éditeur d'avatar (../avatar) : même runtime (common/), même rendu natif (native_gpu/ profil biometric13604, même D3D que
# dash.xex) et mêmes modules XAM/HUD recompilés (bibliothèques libdash_*.so posées à côté de l'exécutable).
#
# Le boilerplate du runtime est dans generated/runtime.cmake (écrit par `runtime codegen biometric_manifest.toml`).
cmake_minimum_required(VERSION 3.25)
project(biometric LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Runtime du dépôt (runtime/), comme dashboards/2.0.13604.0/CMakeLists.txt.
include(${CMAKE_CURRENT_SOURCE_DIR}/../../../cmake/xenondash_runtime.cmake)
include(generated/runtime.cmake)

# Le registre des modules est celui de l'éditeur d'avatar (xam, hud, XUI), pas celui du codegen (vide : aucun [[modules]]).
list(FILTER RUNTIME_ENTRYPOINT_GENERATED_SOURCES EXCLUDE REGEX "module_registry\\.cpp$")

add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../../../common xenondash_common)

# Imports xam.xex du titre sans accroche de common/ : routés vers XAM recompilé, comme ceux de dash.xex (même liste xam_hle.txt).
find_package(Python3 REQUIRED COMPONENTS Interpreter)
set(XD_TITLE_IMPORTS ${CMAKE_CURRENT_BINARY_DIR}/biometric_xam_imports.cpp)
set(XD_IMPORTS_TOOL ${CMAKE_CURRENT_SOURCE_DIR}/../../../tools/gen_title_xam_imports.py)
set(XD_HLE_LIST ${CMAKE_CURRENT_SOURCE_DIR}/../xam_hle.txt)
file(GLOB XD_TITLE_GENERATED CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/generated/biometric/*.cpp
     ${CMAKE_CURRENT_SOURCE_DIR}/generated/biometric/*.h)
add_custom_command(
    OUTPUT ${XD_TITLE_IMPORTS}
    COMMAND Python3::Interpreter ${XD_IMPORTS_TOOL} ${CMAKE_CURRENT_SOURCE_DIR}/generated/biometric ${XD_TITLE_IMPORTS} --dashboard ${XD_HLE_LIST}
    DEPENDS ${XD_IMPORTS_TOOL} ${XD_HLE_LIST} ${XD_TITLE_GENERATED}
    VERBATIM)

# Sources partagées avec le Dashboard (sans rapport avec dash.xex : noyau vidéo, accroches de XAM, trace du HUD) ; pas dash_font_patch.cpp.
set(DASH_SRC ${CMAKE_CURRENT_SOURCE_DIR}/../src)
add_executable(biometric
    src/main.cpp ${CMAKE_CURRENT_SOURCE_DIR}/../avatar/src/module_registry.cpp ${XD_TITLE_IMPORTS}
    ${DASH_SRC}/kernel_video_output.cpp ${DASH_SRC}/hud_d3d_trace.cpp ${DASH_SRC}/xam_neutralize.cpp)
target_include_directories(biometric PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src ${CMAKE_CURRENT_SOURCE_DIR}/../../../common/src)
target_link_libraries(biometric PRIVATE xenondash_common)

set(NGPU_PROFILE biometric13604 CACHE STRING "Version du D3D invité (native_gpu/CMakeLists.txt)" FORCE)
set(NGPU_HUD ON CACHE BOOL "Facade du HUD de XAM" FORCE)
add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../../../native_gpu xenondash_native_gpu)
target_link_libraries(biometric PRIVATE xenondash_native_gpu)
target_compile_definitions(biometric PRIVATE DASH_NATIVE_GPU=1)
# Les modules (dlopen) appellent des fonctions de l'exécutable (hudd3d_call, xam_skip_device_auth...).
set_target_properties(biometric PROPERTIES ENABLE_EXPORTS ON)
runtime_setup_target(biometric)
xd_runtime_beside(biometric)
