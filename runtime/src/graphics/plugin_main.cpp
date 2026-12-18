/**
 * @file        graphics/plugin_main.cpp
 * @brief       rtgpu-xenos plugin entry points
 *
 * @copyright   Copyright (c) 2026 Tom Clay <tomc@tctechstuff.com>
 *              All rights reserved.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#include <string_view>

#include <runtime/graphics/native_guest_renderer.h>
#include <runtime/logging.h>
#include <runtime/system/gpu_plugin.h>

#if RT_HAS_D3D12
#include <runtime/graphics/d3d12/graphics_system.h>
#endif
#if RT_HAS_VULKAN
#include <runtime/graphics/vulkan/graphics_system.h>
#endif

extern "C" RT_GPU_PLUGIN_EXPORT uint32_t rt_gpu_abi_version(void) {
  return runtime::system::kGpuPluginAbiVersion;
}

// Registers the title's native guest-output renderer with this plugin's
// command processors (runtime/graphics/native_guest_renderer.h lives in the
// plugin, so a title linking only the runtime reaches it through dlsym).
extern "C" RT_GPU_PLUGIN_EXPORT bool rt_gpu_get_native_gamma_ramp(uint32_t* entries) {
  return runtime::graphics::GetNativeGuestOutputGammaRamp(entries);
}

extern "C" RT_GPU_PLUGIN_EXPORT void rt_gpu_set_native_guest_output_size(uint32_t width,
                                                                             uint32_t height) {
  runtime::graphics::SetNativeGuestOutputSize(width, height);
}

extern "C" RT_GPU_PLUGIN_EXPORT void rt_gpu_set_native_guest_output_renderer(
    runtime::graphics::NativeGuestOutputRenderer renderer, void* user_data) {
  runtime::graphics::SetNativeGuestOutputRenderer(renderer, user_data);
}

extern "C" RT_GPU_PLUGIN_EXPORT void rt_gpu_set_native_command_sink(
    runtime::graphics::NativeCommandSink sink, void* user_data) {
  runtime::graphics::SetNativeCommandSink(sink, user_data);
}

extern "C" RT_GPU_PLUGIN_EXPORT runtime::system::IGraphicsSystem* rt_gpu_create(
    uint32_t abi_version, const runtime::system::GpuCreateInfo* info) {
  if (abi_version != runtime::system::kGpuPluginAbiVersion) {
    RTLOG_ERROR("rtgpu-xenos: host requested ABI {}, plugin is ABI {}", abi_version,
                 runtime::system::kGpuPluginAbiVersion);
    return nullptr;
  }
  if (!info || info->struct_size < sizeof(runtime::system::GpuCreateInfo)) {
    RTLOG_ERROR("rtgpu-xenos: invalid GpuCreateInfo");
    return nullptr;
  }

  std::string_view backend = info->backend ? info->backend : "any";
#if RT_HAS_D3D12
  if (backend == "any" || backend == "d3d12") {
    return new runtime::graphics::d3d12::D3D12GraphicsSystem();
  }
#endif
#if RT_HAS_VULKAN
  if (backend == "any" || backend == "vulkan") {
    return new runtime::graphics::vulkan::VulkanGraphicsSystem();
  }
#endif
  RTLOG_ERROR("rtgpu-xenos: requested backend '{}' is not compiled into this plugin", backend);
  return nullptr;
}
