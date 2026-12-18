#include <runtime/graphics/nvidia_app_profile.h>

#include <runtime/cvar.h>
#include <runtime/logging.h>
#include <runtime/platform.h>

RTCVAR_DEFINE_BOOL(nvidia_prefer_max_performance, true, "GPU",
                    "Write 'Power management mode = Prefer maximum performance' into the NVIDIA "
                    "driver's application profile for this executable at startup, preventing the "
                    "driver from parking the GPU in a low P-state after load-screen lulls (the "
                    "sticky low-fps state). Setting this to false only skips the write; it does "
                    "not remove an already-written profile");


namespace runtime::graphics {

void ApplyNvidiaMaxPerformanceProfile() {}

}  // namespace runtime::graphics

