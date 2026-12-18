# rtaudio - Audio subsystem library
# Audio processing and XMA decoding for Xbox 360 emulation

add_library(rtaudio OBJECT
    
    audio_driver.cpp
    audio_system.cpp
    downmix.cpp
    xma_context.cpp
    xma_decoder.cpp
    xma_register_file.cpp
    # NOP backend (always available)
    nop/nop_audio_system.cpp
    # SDL backend
    sdl/sdl_audio_system.cpp
    sdl/sdl_audio_driver.cpp
)
add_library(runtime::audio ALIAS rtaudio)

rt_target_pch(rtaudio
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
)

target_include_directories(rtaudio PUBLIC
    $<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
)

target_link_libraries(rtaudio
    PUBLIC rtcore SDL3::SDL3
    PRIVATE libavcodec libavutil
)
