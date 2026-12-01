/**
 * @file        graphics/plugin_main.cpp
 * @brief       rexgpu-xenos plugin entry points
 *
 * @copyright   Copyright (c) 2026 Tom Clay <tomc@tctechstuff.com>
 *              All rights reserved.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#include <string_view>

#include <rex/graphics/native_guest_renderer.h>
#include <rex/logging.h>
#include <rex/system/gpu_plugin.h>

#if REX_HAS_D3D12
#include <rex/graphics/d3d12/graphics_system.h>
#endif
#if REX_HAS_VULKAN
#include <rex/graphics/vulkan/graphics_system.h>
#endif

extern "C" REX_GPU_PLUGIN_EXPORT uint32_t rex_gpu_abi_version(void) {
  return rex::system::kGpuPluginAbiVersion;
}

// Registers the title's native guest-output renderer with this plugin's
// command processors (rex/graphics/native_guest_renderer.h lives in the
// plugin, so a title linking only the runtime reaches it through dlsym).
extern "C" REX_GPU_PLUGIN_EXPORT bool rex_gpu_get_native_gamma_ramp(uint32_t* entries) {
  return rex::graphics::GetNativeGuestOutputGammaRamp(entries);
}

extern "C" REX_GPU_PLUGIN_EXPORT void rex_gpu_set_native_guest_output_size(uint32_t width,
                                                                             uint32_t height) {
  rex::graphics::SetNativeGuestOutputSize(width, height);
}

extern "C" REX_GPU_PLUGIN_EXPORT void rex_gpu_set_native_guest_output_renderer(
    rex::graphics::NativeGuestOutputRenderer renderer, void* user_data) {
  rex::graphics::SetNativeGuestOutputRenderer(renderer, user_data);
}

extern "C" REX_GPU_PLUGIN_EXPORT void rex_gpu_set_native_command_sink(
    rex::graphics::NativeCommandSink sink, void* user_data) {
  rex::graphics::SetNativeCommandSink(sink, user_data);
}

extern "C" REX_GPU_PLUGIN_EXPORT rex::system::IGraphicsSystem* rex_gpu_create(
    uint32_t abi_version, const rex::system::GpuCreateInfo* info) {
  if (abi_version != rex::system::kGpuPluginAbiVersion) {
    REXLOG_ERROR("rexgpu-xenos: host requested ABI {}, plugin is ABI {}", abi_version,
                 rex::system::kGpuPluginAbiVersion);
    return nullptr;
  }
  if (!info || info->struct_size < sizeof(rex::system::GpuCreateInfo)) {
    REXLOG_ERROR("rexgpu-xenos: invalid GpuCreateInfo");
    return nullptr;
  }

  std::string_view backend = info->backend ? info->backend : "any";
#if REX_HAS_D3D12
  if (backend == "any" || backend == "d3d12") {
    return new rex::graphics::d3d12::D3D12GraphicsSystem();
  }
#endif
#if REX_HAS_VULKAN
  if (backend == "any" || backend == "vulkan") {
    return new rex::graphics::vulkan::VulkanGraphicsSystem();
  }
#endif
  REXLOG_ERROR("rexgpu-xenos: requested backend '{}' is not compiled into this plugin", backend);
  return nullptr;
}
