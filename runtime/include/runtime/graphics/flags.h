/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2020 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 *
 * @modified    Tom Clay, 2026 - Adapted for Runtime runtime
 */

#pragma once

#include <runtime/cvar.h>

// GPU Core
RTCVAR_DECLARE(bool, vsync);
RTCVAR_DECLARE(bool, clear_memory_page_state);
RTCVAR_DECLARE(bool, half_pixel_offset);
RTCVAR_DECLARE(bool, async_shader_compilation);

// GPU Resolution / Readback / Queries
RTCVAR_DECLARE(int32_t, resolution_scale);
RTCVAR_DECLARE(int32_t, draw_resolution_scale_x);
RTCVAR_DECLARE(int32_t, draw_resolution_scale_y);
RTCVAR_DECLARE(bool, resolve_resolution_scale_fill_half_pixel_offset);
RTCVAR_DECLARE(bool, draw_resolution_scaled_texture_offsets);
RTCVAR_DECLARE(std::string, readback_resolve);
RTCVAR_DECLARE(bool, readback_resolve_half_pixel_offset);
RTCVAR_DECLARE(int32_t, native_render_force_resolve_readback_max_length);
RTCVAR_DECLARE(int32_t, native_render_force_resolve_readback_min_length);
RTCVAR_DECLARE(int32_t, readback_resolve_force_length);
RTCVAR_DECLARE(int32_t, native_render_targeted_readback_min_interval_ms);
RTCVAR_DECLARE(bool, readback_memexport);
RTCVAR_DECLARE(bool, readback_memexport_fast);
RTCVAR_DECLARE(bool, occlusion_query_enable);
RTCVAR_DECLARE(int32_t, query_occlusion_fake_sample_count);

// GPU Depth / Render Target Behavior
RTCVAR_DECLARE(bool, depth_float24_round);
RTCVAR_DECLARE(bool, depth_float24_convert_in_pixel_shader);
RTCVAR_DECLARE(bool, depth_transfer_not_equal_test);
RTCVAR_DECLARE(bool, native_stencil_value_output);
RTCVAR_DECLARE(bool, native_stencil_value_output_d3d12_intel);
RTCVAR_DECLARE(bool, gamma_render_target_as_unorm16);
RTCVAR_DECLARE(bool, native_2x_msaa);
RTCVAR_DECLARE(bool, snorm16_render_target_full_range);
RTCVAR_DECLARE(bool, mrt_edram_used_range_clamp_to_min);
RTCVAR_DECLARE(bool, direct_host_resolve);

// GPU Textures
RTCVAR_DECLARE(bool, gpu_allow_invalid_fetch_constants);
RTCVAR_DECLARE(bool, gpu_3d_to_2d_texture);
RTCVAR_DECLARE(int32_t, anisotropic_override);
RTCVAR_DECLARE(int32_t, texture_cache_memory_limit_render_to_texture);
RTCVAR_DECLARE(int32_t, texture_cache_memory_limit_soft);
RTCVAR_DECLARE(int32_t, texture_cache_memory_limit_hard);
RTCVAR_DECLARE(int32_t, texture_cache_memory_limit_soft_lifetime);
RTCVAR_DECLARE(bool, non_seamless_cube_map);

// GPU Primitive Processing
RTCVAR_DECLARE(bool, execute_unclipped_draw_vs_on_cpu);
RTCVAR_DECLARE(bool, execute_unclipped_draw_vs_on_cpu_for_psi_render_backend);
RTCVAR_DECLARE(bool, execute_unclipped_draw_vs_on_cpu_with_scissor);
RTCVAR_DECLARE(bool, force_convert_line_loops_to_strips);
RTCVAR_DECLARE(bool, force_convert_quad_lists_to_triangle_lists);
RTCVAR_DECLARE(bool, force_convert_triangle_fans_to_lists);
RTCVAR_DECLARE(int32_t, primitive_processor_cache_min_indices);

// GPU Debug
RTCVAR_DECLARE(bool, gpu_debug_markers);
bool IsGpuDebugMarkersEnabled();

// GPU Alpha Test
RTCVAR_DECLARE(bool, use_fuzzy_alpha_epsilon);

// GPU Shader Translation
RTCVAR_DECLARE(std::string, dump_shaders);
RTCVAR_DECLARE(std::string, swap_post_effect);

#if RT_HAS_VULKAN
RTCVAR_DECLARE(bool, vulkan_sparse_shared_memory);
RTCVAR_DECLARE(bool, vulkan_submit_on_primary_buffer_end);
RTCVAR_DECLARE(bool, vulkan_dynamic_rendering);
RTCVAR_DECLARE(bool, vulkan_async_skip_incomplete_frames);
RTCVAR_DECLARE(int32_t, vulkan_async_placeholder_max_consecutive_skips);
RTCVAR_DECLARE(int32_t, vulkan_debug_log_frame_summaries_remaining);
RTCVAR_DECLARE(int32_t, vulkan_debug_frame_summary_interval_frames);
RTCVAR_DECLARE(int32_t, vulkan_debug_log_resolve_decisions_remaining);
RTCVAR_DECLARE(int32_t, vulkan_debug_log_team_profile_background_candidates_remaining);
RTCVAR_DECLARE(int32_t, vulkan_debug_log_team_profile_background_bindings_remaining);
RTCVAR_DECLARE(int32_t, vulkan_debug_log_team_profile_background_draws_remaining);
RTCVAR_DECLARE(int32_t, vulkan_readback_resolve_max_length);
RTCVAR_DECLARE(int32_t, vulkan_readback_resolve_min_address);
RTCVAR_DECLARE(int32_t, vulkan_readback_resolve_max_address);
RTCVAR_DECLARE(int32_t, vulkan_pipeline_creation_threads);
RTCVAR_DECLARE(bool, vulkan_tessellation_wireframe);
RTCVAR_DECLARE(bool, vulkan_force_expand_point_sprites_in_vs);
RTCVAR_DECLARE(bool, vulkan_force_expand_rectangle_lists_in_vs);
RTCVAR_DECLARE(bool, vulkan_force_convert_quad_lists_to_triangle_lists);
RTCVAR_DECLARE(std::string, render_target_path_vulkan);
// Legacy backend compatibility aliases for shared readback controls.
RTCVAR_DECLARE(bool, vulkan_readback_resolve);
RTCVAR_DECLARE(bool, vulkan_readback_memexport);
#endif  // RT_HAS_VULKAN

#if RT_HAS_D3D12
RTCVAR_DECLARE(bool, dxbc_switch);
RTCVAR_DECLARE(bool, dxbc_source_map);
RTCVAR_DECLARE(bool, d3d12_bindless);
RTCVAR_DECLARE(bool, d3d12_submit_on_primary_buffer_end);
RTCVAR_DECLARE(bool, d3d12_dxbc_disasm);
RTCVAR_DECLARE(bool, d3d12_dxbc_disasm_dxilconv);
RTCVAR_DECLARE(int32_t, d3d12_pipeline_creation_threads);
RTCVAR_DECLARE(bool, d3d12_tessellation_wireframe);
RTCVAR_DECLARE(bool, d3d12_tiled_shared_memory);
RTCVAR_DECLARE(std::string, render_target_path_d3d12);
// Legacy backend compatibility aliases for shared readback controls.
RTCVAR_DECLARE(bool, d3d12_readback_memexport);
RTCVAR_DECLARE(bool, d3d12_readback_resolve);
#endif  // RT_HAS_D3D12

#define XE_GPU_FINE_GRAINED_DRAW_SCOPES 1
