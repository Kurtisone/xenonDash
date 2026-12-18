// skate1 - native D3D layer (see docs/ngpu_core.md)

#pragma once

namespace runtime {
class Runtime;
}

// Called once at startup; does nothing unless native_gpu is set.
void StartNativeGpu(runtime::Runtime* runtime);
