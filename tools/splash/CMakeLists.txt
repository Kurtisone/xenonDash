# Écran de lancement de l'AppImage (tools/make_appimage.sh le construit et l'embarque en usr/bin/xd_splash).
# SDL3 statique et imstb_truetype.h viennent du runtime construit (out/runtime/stage).
#   cmake -S tools/splash -B out/splash -G Ninja -DXD_STAGE=<out/runtime/stage> && cmake --build out/splash
cmake_minimum_required(VERSION 3.16)
project(xd_splash C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

set(XD_STAGE "${CMAKE_CURRENT_SOURCE_DIR}/../../out/runtime/stage" CACHE PATH "Runtime construit")
find_package(SDL3 REQUIRED CONFIG COMPONENTS SDL3-static PATHS ${XD_STAGE}/lib/cmake/SDL3 NO_DEFAULT_PATH)
find_package(Vulkan REQUIRED)

add_executable(xd_splash splash.cpp)
target_include_directories(xd_splash SYSTEM PRIVATE ${XD_STAGE}/include)
target_compile_options(xd_splash PRIVATE -Wall -Wextra -Wno-unused-function -Wno-missing-field-initializers)
target_link_libraries(xd_splash PRIVATE SDL3::SDL3-static Vulkan::Vulkan)
# SteamOS : pas de dépendance à la libstdc++ de la machine de build
target_link_options(xd_splash PRIVATE -static-libstdc++ -static-libgcc)
