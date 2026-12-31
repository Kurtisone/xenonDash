cmake_minimum_required(VERSION 3.20)

set(CMAKE_CXX_STANDARD 17)

project("XenosRecomp-ALL")

set(XENOS_RECOMP_THIRDPARTY_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/thirdparty")

# XenonDash : dépendances statiques à chaque configuration. xxHash écrit BUILD_SHARED_LIBS=ON dans le cache : à la configuration
# suivante fmt, ajouté avant lui, devenait partagé et le binaire ne démarrait plus (libfmt.so.11 hors du RPATH).
set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)

add_subdirectory(${XENOS_RECOMP_THIRDPARTY_ROOT})
add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/XenosRecomp")
