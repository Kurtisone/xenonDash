// skate1 - native D3D layer: one-frame capture (see frame_capture.cpp)

#pragma once

#include <cstdint>

#include <runtime/ppc/context.h>

namespace runtime::memory {
class Memory;
}

void StartFrameCapture(runtime::memory::Memory* memory);

// Called from the Swap hook (src/frame_cap.cpp) before D3D's Swap runs.
void FrameCaptureOnSwap(const PPCContext& ctx, uint8_t* base);
