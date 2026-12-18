# rtinput - Input system library
# Input system and drivers for Xbox 360 controller emulation

add_library(rtinput OBJECT
    input_system.cpp
    device_assignment.cpp
    state_merge.cpp
    mnk/mnk_input_driver.cpp
    nop/nop_input_driver.cpp
)
add_library(runtime::input ALIAS rtinput)

rt_target_pch(rtinput
    <mutex>
    <runtime/math.h>
    <runtime/string.h>
    <runtime/memory.h>
    <runtime/filesystem.h>
    <runtime/thread.h>
    <runtime/thread/mutex.h>
    <runtime/ppc/context.h>
    <runtime/system/kernel_state.h>
    <runtime/system/xthread.h>
    <runtime/ui/window.h>
    <runtime/ui/presenter.h>
)

target_include_directories(rtinput PUBLIC
    $<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
)
if(WIN32)
    target_sources(rtinput PRIVATE sdl/sdl_input_driver.cpp xinput/xinput_input_driver.cpp)
else()
    target_sources(rtinput PRIVATE sdl/sdl_input_driver.cpp)
endif()

target_link_libraries(rtinput PUBLIC rtcore rtui SDL3::SDL3)
