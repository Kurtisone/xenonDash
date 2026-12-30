add_library(rtfilesystem OBJECT
    device.cpp
    entry.cpp
    virtual_file_system.cpp
    devices/disc_image_device.cpp
    devices/disc_image_entry.cpp
    devices/disc_image_file.cpp
    devices/game_source.cpp
    devices/host_path_device.cpp
    devices/host_path_entry.cpp
    devices/host_path_file.cpp
    devices/null_device.cpp
    devices/null_entry.cpp
    devices/null_file.cpp
    devices/stfs_container_device.cpp
    devices/stfs_container_entry.cpp
    devices/stfs_container_file.cpp
)
add_library(runtime::filesystem ALIAS rtfilesystem)

rt_target_pch(rtfilesystem
    <mutex>
    <runtime/math.h>
    <runtime/string.h>
    <runtime/memory.h>
    <runtime/filesystem.h>
    <runtime/thread/mutex.h>
    <runtime/system/xtypes.h>
    <runtime/system/xmemory.h>
)

target_link_libraries(rtfilesystem PUBLIC rtcore)
target_include_directories(rtfilesystem PUBLIC
    $<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
)
target_include_directories(rtfilesystem PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/devices)
