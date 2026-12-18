// skate1 - native D3D layer: live rendering (see live_renderer.cpp)

#pragma once

#include <filesystem>
#include <cstdint>

#include <runtime/ppc/context.h>

namespace plume {
struct RenderDevice;
}
namespace runtime::memory {
class Memory;
}

void StartLiveRenderer(plume::RenderDevice* device, runtime::memory::Memory* memory,
                       const std::filesystem::path& cache_folder);

// A hooked D3D call has run: `before` holds its arguments, `result` its r3.
void LiveRendererOnCall(uint32_t function, const PPCContext& before, uint32_t result, uint8_t* base);

// Called from the Swap hook before D3D's Swap runs.
void LiveRendererOnSwap(uint8_t* base);
