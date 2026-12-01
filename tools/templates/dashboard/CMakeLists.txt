# dash @VERSION@ - projet ReXGlue (gabarit : tools/templates/dashboard, copié par tools/port_dashboard.sh).
#
# Le boilerplate du runtime est dans generated/rexglue.cmake (écrit par `rexglue codegen`), après cmake/xenondash_runtime.cmake.

cmake_minimum_required(VERSION 3.25)
project(dash LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Runtime du dépôt (runtime/) : construit ou reconstruit automatiquement quand ses sources changent.
include(${CMAKE_CURRENT_SOURCE_DIR}/../../cmake/xenondash_runtime.cmake)
include(generated/rexglue.cmake)

# Code partagé entre versions (bibliothèque OBJECT : tous les hooks sont liés)
add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../../common xenondash_common)

# Sources propres à la version : main.cpp, plus tout autre src/*.cpp (stubs d'imports, hooks de diagnostic...)
file(GLOB DASH_SOURCES CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/src/*.cpp)

if(WIN32)
    add_executable(dash WIN32 ${DASH_SOURCES})
else()
    add_executable(dash ${DASH_SOURCES})
endif()

target_link_libraries(dash PRIVATE xenondash_common)
# Rendu natif D3D (remplace l'émulation du GPU Xenos) : voir docs/ngpu_core.md. Désactivé par défaut ;
# ne s'applique qu'aux versions dont la cartographie D3D existe (native_gpu/ : 6770 pour l'instant).
option(DASH_NATIVE_GPU "Rendu natif au niveau D3D (native_gpu/) pour cette version" OFF)
if(DASH_NATIVE_GPU)
    add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../../native_gpu xenondash_native_gpu)
    target_link_libraries(dash PRIVATE xenondash_native_gpu)
    target_compile_definitions(dash PRIVATE DASH_NATIVE_GPU=1)
endif()
rexglue_setup_target(dash)
xd_runtime_beside(dash)
