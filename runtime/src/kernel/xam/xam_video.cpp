/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2022 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 *
 * @modified    Tom Clay, 2026 - Adapted for Runtime runtime
 */

#include <runtime/kernel/xam/private.h>
#include <runtime/kernel/xboxkrnl/video.h>
#include <runtime/logging.h>
#include <runtime/hook.h>
#include <runtime/types.h>
#include <runtime/system/kernel_state.h>
#include <runtime/system/xtypes.h>

namespace runtime {
namespace kernel {
namespace xam {
using namespace runtime::system;

void XGetVideoMode_entry(ppc_ptr_t<X_VIDEO_MODE> video_mode) {
  // TODO(benvanik): actually check to see if these are the same.
  xboxkrnl::VdQueryVideoMode(std::move(video_mode));
}

u32 XGetVideoCapabilities_entry() {
  return 0;
}

}  // namespace xam
}  // namespace kernel
}  // namespace runtime

RT_EXPORT(__imp__XGetVideoMode, runtime::kernel::xam::XGetVideoMode_entry)
RT_EXPORT(__imp__XGetVideoCapabilities, runtime::kernel::xam::XGetVideoCapabilities_entry)

RT_EXPORT_STUB(__imp__XGetVideoFlags);
RT_EXPORT_STUB(__imp__XGetVideoStandard);
RT_EXPORT_STUB(__imp__XamLoadExtraAVCodecs2);
RT_EXPORT_STUB(__imp__XamUnloadExtraAVCodecs2);
