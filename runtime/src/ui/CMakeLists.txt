# rtui

# Core UI sources
set(RTUI_CORE_SOURCES
    fonts_inter.cpp
    graphics_device_list.cpp
    graphics_upload_buffer_pool.cpp
    graphics_util.cpp
    image_decode.cpp
    imgui_dialog.cpp
    imgui_drawer.cpp
    immediate_drawer.cpp
    keybinds.cpp
    menu_item.cpp
    presenter.cpp
    renderdoc_api.cpp
    sdl_virtual_key.cpp
    window.cpp
    window_sdl.cpp
    windowed_app.cpp
    windowed_app_context.cpp
    windowed_app_context_sdl.cpp
)

# Optional overlay dialogs
set(RTUI_OVERLAY_SOURCES
    overlay/achievement_icon_cache.cpp
    overlay/achievement_toast.cpp
    overlay/achievements_overlay.cpp
    overlay/debug_overlay.cpp
    overlay/console_overlay.cpp
    overlay/fps_overlay.cpp
    overlay/quit_overlay.cpp
    overlay/acquire_wizard_overlay.cpp
    overlay/install_wizard_overlay.cpp
    overlay/wizard_screen.cpp
    overlay/simple_settings_overlay.cpp
    overlay/console_commands.cpp
    overlay/settings_overlay.cpp
)

# Vulkan UI backend
set(RTUI_VULKAN_SOURCES
    vulkan/linked_type_descriptor_set_allocator.cpp
    vulkan/vulkan_moltenvk.cpp
    vulkan/single_layout_descriptor_set_pool.cpp
    vulkan/spirv_tools_context.cpp
    vulkan/ui_samplers.cpp
    vulkan/vulkan_device.cpp
    vulkan/vulkan_immediate_drawer.cpp
    vulkan/vulkan_instance.cpp
    vulkan/vulkan_mem_alloc.cpp
    vulkan/vulkan_presenter.cpp
    vulkan/vulkan_provider.cpp
    vulkan/vulkan_submission_tracker.cpp
    vulkan/vulkan_upload_buffer_pool.cpp
    vulkan/vulkan_util.cpp
)

# D3D12 UI backend
if(RUNTIME_USE_D3D12)
    set(RTUI_D3D12_SOURCES
        d3d12/d3d12_cpu_descriptor_pool.cpp
        d3d12/d3d12_descriptor_heap_pool.cpp
        d3d12/d3d12_immediate_drawer.cpp
        d3d12/d3d12_presenter.cpp
        d3d12/d3d12_provider.cpp
        d3d12/d3d12_submission_tracker.cpp
        d3d12/d3d12_upload_buffer_pool.cpp
        d3d12/d3d12_util.cpp
    )
endif()

# Platform-specific sources (windowing itself is SDL3, platform-independent)
if(WIN32)
    set(RTUI_PLATFORM_SOURCES
        surface_win.cpp
    )
elseif(APPLE)
    set(RTUI_PLATFORM_SOURCES
        surface_mac.cpp
    )
elseif(ANDROID)
    # surface_android.h is header-only.
    set(RTUI_PLATFORM_SOURCES)
else()
    set(RTUI_PLATFORM_SOURCES
        surface_gnulinux.cpp
    )
endif()

# Combine sources
set(RTUI_SOURCES
    ${RTUI_CORE_SOURCES}
    ${RTUI_OVERLAY_SOURCES}
    ${RTUI_PLATFORM_SOURCES}
)

if(RUNTIME_USE_VULKAN)
    list(APPEND RTUI_SOURCES ${RTUI_VULKAN_SOURCES})
endif()

if(RUNTIME_USE_D3D12)
    list(APPEND RTUI_SOURCES ${RTUI_D3D12_SOURCES})
endif()

add_library(rtui OBJECT ${RTUI_SOURCES})
add_library(runtime::ui ALIAS rtui)

rt_target_pch(rtui <runtime/math.h>)

target_include_directories(rtui PUBLIC
    $<BUILD_INTERFACE:${RUNTIME_ROOT}/include>
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
)
target_include_directories(rtui PRIVATE
    ${PROJECT_BINARY_DIR}/include  # Generated macOS Vulkan path data
    ${RUNTIME_ROOT}/src  # For ui/shaders/bytecode includes
    ${RUNTIME_ROOT}/thirdparty/stb  # stb_image.h for icon decoding
)

target_link_libraries(rtui PUBLIC
    rtcore
    renderdoc
    imgui::imgui
    SDL3::SDL3
)
target_link_libraries(rtui PRIVATE utf8cpp)

if(RUNTIME_FIDELITYFX_SOURCE_DIR AND EXISTS "${RUNTIME_FIDELITYFX_SOURCE_DIR}/sdk/include")
    target_include_directories(rtui PRIVATE
        "${RUNTIME_FIDELITYFX_SOURCE_DIR}/sdk/include"
        "${RUNTIME_FIDELITYFX_SOURCE_DIR}/ffx-api/include"
    )
    target_compile_definitions(rtui PRIVATE RT_HAS_FIDELITYFX_SDK=1)
endif()

set(RTUI_HAS_FIDELITYFX_RUNTIME OFF)
if(TARGET amd_fidelityfx_vk)
    target_link_libraries(rtui PRIVATE amd_fidelityfx_vk)
    set(RTUI_HAS_FIDELITYFX_RUNTIME ON)
endif()
if(TARGET amd_fidelityfx_dx12)
    target_link_libraries(rtui PRIVATE amd_fidelityfx_dx12)
    set(RTUI_HAS_FIDELITYFX_RUNTIME ON)
endif()
if(RTUI_HAS_FIDELITYFX_RUNTIME)
    target_compile_definitions(rtui PRIVATE RT_HAS_FIDELITYFX_RUNTIME=1)
endif()

if(RUNTIME_USE_VULKAN)
    target_link_libraries(rtui PUBLIC
        Vulkan::Headers
        GPUOpen::VulkanMemoryAllocator
        spirv-tools-headers
    )
endif()

# Platform-specific dependencies
if(ANDROID)
    target_link_libraries(rtui PUBLIC android log)
elseif(UNIX AND NOT APPLE)
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(X11_XCB REQUIRED x11-xcb)
    # Required, not optional: vulkan/api.h pulls in <wayland-client.h> on every
    # Linux build.
    pkg_check_modules(WAYLAND REQUIRED wayland-client)

    target_include_directories(rtui PUBLIC
        ${X11_XCB_INCLUDE_DIRS}
        ${WAYLAND_INCLUDE_DIRS}
    )
    target_link_libraries(rtui PUBLIC
        ${X11_XCB_LIBRARIES}
        ${WAYLAND_LIBRARIES}
    )
elseif(APPLE)
    target_link_libraries(rtui PRIVATE "-framework CoreFoundation")
endif()

if(WIN32)
    target_link_libraries(rtui PUBLIC dxgi dxguid)
endif()

# D3D12 backend dependencies (dxgi/dxguid linked unconditionally on Windows above)
if(RUNTIME_USE_D3D12)
    target_link_libraries(rtui PUBLIC dxc-headers)
endif()

