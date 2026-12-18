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
#include <runtime/logging.h>
#include <runtime/hook.h>
#include <runtime/types.h>
#include <runtime/system/kernel_state.h>
#include <runtime/system/xtypes.h>

namespace runtime {
namespace kernel {
namespace xam {

u32 XamAvatarInitialize_entry(u32 unk1,                  // 1, 4, etc
                              u32 unk2,                  // 0 or 1
                              u32 processor_number,      // for thread creation?
                              mapped_u32 function_ptrs,  // 20b, 5 pointers
                              mapped_void unk5,          // ptr in data segment
                              u32 unk6                   // flags - 0x00300000, 0x30, etc
) {
  // Negative to fail. Game should immediately call XamAvatarShutdown.
  return ~0u;
}

void XamAvatarShutdown_entry() {
  // No-op.
}

}  // namespace xam
}  // namespace kernel
}  // namespace runtime

RT_EXPORT(__imp__XamAvatarInitialize, runtime::kernel::xam::XamAvatarInitialize_entry)
RT_EXPORT(__imp__XamAvatarShutdown, runtime::kernel::xam::XamAvatarShutdown_entry)

RT_EXPORT_STUB(__imp__XamAvatarBeginEnumAssets);
RT_EXPORT_STUB(__imp__XamAvatarEndEnumAssets);
RT_EXPORT_STUB(__imp__XamAvatarEnumAssets);
RT_EXPORT_STUB(__imp__XamAvatarGenerateMipMaps);
RT_EXPORT_STUB(__imp__XamAvatarGetAssetBinary);
RT_EXPORT_STUB(__imp__XamAvatarGetAssetIcon);
RT_EXPORT_STUB(__imp__XamAvatarGetAssets);
RT_EXPORT_STUB(__imp__XamAvatarGetAssetsResultSize);
RT_EXPORT_STUB(__imp__XamAvatarGetInstalledAssetPackageDescription);
RT_EXPORT_STUB(__imp__XamAvatarGetInstrumentation);
RT_EXPORT_STUB(__imp__XamAvatarGetManifestLocalUser);
RT_EXPORT_STUB(__imp__XamAvatarGetManifestsByXuid);
RT_EXPORT_STUB(__imp__XamAvatarGetMetadataRandom);
RT_EXPORT_STUB(__imp__XamAvatarGetMetadataSignedOutProfile);
RT_EXPORT_STUB(__imp__XamAvatarGetMetadataSignedOutProfileCount);
RT_EXPORT_STUB(__imp__XamAvatarLoadAnimation);
RT_EXPORT_STUB(__imp__XamAvatarManifestGetBodyType);
RT_EXPORT_STUB(__imp__XamAvatarReinstallAwardedAsset);
RT_EXPORT_STUB(__imp__XamAvatarSetCustomAsset);
RT_EXPORT_STUB(__imp__XamAvatarSetManifest);
RT_EXPORT_STUB(__imp__XamAvatarSetMocks);
RT_EXPORT_STUB(__imp__XamAvatarWearNow);
