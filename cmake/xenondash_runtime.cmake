# SPDX-License-Identifier: GPL-3.0-or-later
# Runtime de XenonDash (runtime/ du dépôt) pour un projet consommateur : Dashboard, éditeur d'avatar, jeu recompilé
# (gabarit tools/templates/game). À inclure AVANT generated/rexglue.cmake :
#
#   include(<racine du dépôt>/cmake/xenondash_runtime.cmake)
#   include(generated/rexglue.cmake)
#   ...
#   xd_runtime_beside(<exécutable>)   # librexruntime.so à côté de l'exécutable (RUNPATH $ORIGIN)
#
# 1. Au configure : tools/runtime.py ensure construit le runtime (out/runtime) s'il est absent ou si l'empreinte de ses
#    sources a changé, puis ses cibles (rex::runtime, rex::rexglue...) sont importées depuis out/runtime/stage.
# 2. À chaque construction : les sources du runtime sont des dépendances du configure (CMAKE_CONFIGURE_DEPENDS). Modifier
#    runtime/ relance donc le configure du projet (donc la reconstruction incrémentale du runtime) avant toute compilation,
#    et le projet se recompile ou se relie contre le runtime à jour. Rien n'est à installer à la main.
# Un seul runtime construit par copie du dépôt, partagé par tous les projets : le Dashboard, ses modules XAM recompilés
# (libdash_*.so) et les jeux en mode titre chargent la même librexruntime.so dans un même processus.
# Copie empaquetée (AppImage, recompilation de jeux) : runtime précompilé embarqué, sans sources ni reconstruction.
include_guard(GLOBAL)

get_filename_component(XD_ROOT "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)
find_program(XD_PYTHON NAMES python3 python REQUIRED)
execute_process(
    COMMAND "${XD_PYTHON}" "${XD_ROOT}/tools/runtime.py" ensure --print-stage
    RESULT_VARIABLE _xd_rt_rc
    OUTPUT_VARIABLE XD_RUNTIME_STAGE
    OUTPUT_STRIP_TRAILING_WHITESPACE)
if(NOT _xd_rt_rc EQUAL 0 OR NOT IS_DIRECTORY "${XD_RUNTIME_STAGE}")
    message(FATAL_ERROR "Runtime XenonDash : construction impossible (python3 tools/runtime.py ensure ; journal out/runtime/build.log)")
endif()
file(READ "${XD_RUNTIME_STAGE}/fingerprint.json" _xd_rt_stamp)
string(JSON XD_RUNTIME_FINGERPRINT GET "${_xd_rt_stamp}" fingerprint)
message(STATUS "Runtime XenonDash ${XD_RUNTIME_FINGERPRINT} (${XD_RUNTIME_STAGE})")

# Sources du runtime -> dépendances du configure (seulement avec les sources : pas dans une copie empaquetée).
# Mêmes dossiers que l'empreinte de tools/runtime.py ; un changement de commit d'un sous-module de runtime/thirdparty est
# vu au prochain configure (ou par python3 tools/runtime.py ensure).
if(EXISTS "${XD_ROOT}/runtime/CMakeLists.txt")
    file(GLOB_RECURSE _xd_rt_deps CONFIGURE_DEPENDS
        "${XD_ROOT}/runtime/src/*" "${XD_ROOT}/runtime/include/*" "${XD_ROOT}/runtime/resources/*" "${XD_ROOT}/runtime/cmake/*")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
        ${_xd_rt_deps} "${XD_ROOT}/runtime/CMakeLists.txt" "${XD_ROOT}/runtime/thirdparty/CMakeLists.txt"
        "${XD_ROOT}/tools/runtime.py")
endif()

# Cibles du runtime : uniquement celles de out/runtime/stage (jamais un paquet rexglue, fmt, spdlog ou SDL3 du système ni
# d'un autre préfixe). Les réglages de recherche sont rétablis ensuite (pkg-config, Vulkan... du projet restent trouvés) ;
# out/runtime/stage reste en tête de CMAKE_PREFIX_PATH (dépendances du runtime : fmt, spdlog, SDL3, en-têtes Vulkan).
foreach(_v CMAKE_FIND_USE_SYSTEM_ENVIRONMENT_PATH CMAKE_FIND_USE_PACKAGE_REGISTRY CMAKE_FIND_USE_SYSTEM_PACKAGE_REGISTRY)
    set(_xd_saved_${_v} "${${_v}}")
endforeach()
set(CMAKE_FIND_USE_SYSTEM_ENVIRONMENT_PATH OFF)
set(CMAKE_FIND_USE_PACKAGE_REGISTRY OFF)
set(CMAKE_FIND_USE_SYSTEM_PACKAGE_REGISTRY OFF)
list(PREPEND CMAKE_PREFIX_PATH "${XD_RUNTIME_STAGE}")
find_package(rexglue CONFIG REQUIRED QUIET NO_DEFAULT_PATH PATHS "${XD_RUNTIME_STAGE}/lib/cmake/rexglue")
foreach(_v CMAKE_FIND_USE_SYSTEM_ENVIRONMENT_PATH CMAKE_FIND_USE_PACKAGE_REGISTRY CMAKE_FIND_USE_SYSTEM_PACKAGE_REGISTRY)
    if(_xd_saved_${_v} STREQUAL "")
        unset(${_v})
    else()
        set(${_v} "${_xd_saved_${_v}}")
    endif()
endforeach()

# librexruntime.so à côté d'un exécutable (RUNPATH $ORIGIN) : lancement sans LD_LIBRARY_PATH. La copie suit chaque
# édition de liens de l'exécutable, qui suit elle-même toute reconstruction de la bibliothèque (dépendance de liaison).
function(xd_runtime_beside target)
    add_custom_command(TARGET ${target} POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${XD_RUNTIME_STAGE}/lib/librexruntime.so" "$<TARGET_FILE_DIR:${target}>/"
        VERBATIM)
endfunction()
