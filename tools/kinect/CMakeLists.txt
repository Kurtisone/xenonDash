# Outil autonome de test du pilote Kinect hôte (non intégré au build du Dashboard).
#   cmake -S tools/kinect -B build-kinect && cmake --build build-kinect
cmake_minimum_required(VERSION 3.16)
project(kinect_probe CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

find_package(PkgConfig REQUIRED)
pkg_check_modules(LIBUSB REQUIRED IMPORTED_TARGET libusb-1.0)
find_package(Threads REQUIRED)

add_executable(kinect_probe
  kinect_probe.cpp
  ${CMAKE_CURRENT_SOURCE_DIR}/../../common/src/kinect/kinect_host.cpp)
target_include_directories(kinect_probe PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../../common/src/kinect)
target_compile_options(kinect_probe PRIVATE -Wall -Wextra)
target_link_libraries(kinect_probe PRIVATE PkgConfig::LIBUSB Threads::Threads)
