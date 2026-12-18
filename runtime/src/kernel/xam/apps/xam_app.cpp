/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2021 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 *
 * @modified    Tom Clay, 2026 - Adapted for Runtime runtime
 */

#include <runtime/kernel/xam/apps/app.h>
#include <runtime/logging.h>
#include <runtime/system/kernel_state.h>
#include <runtime/system/xenumerator.h>
#include <runtime/thread.h>

namespace runtime {
namespace kernel {
namespace xam {
using namespace runtime::system;
using namespace runtime::system::xam;
namespace apps {
using namespace runtime::system;

XamApp::XamApp(KernelState* kernel_state) : App(kernel_state, 0xFE) {}

X_HRESULT XamApp::DispatchMessageSync(uint32_t message, uint32_t buffer_ptr,
                                      uint32_t buffer_length) {
  // NOTE: buffer_length may be zero or valid.
  auto buffer = memory_->TranslateVirtual(buffer_ptr);
  switch (message) {
    case 0x0002000E: {
      struct message_data {
        runtime::be<uint32_t> user_index;
        runtime::be<uint32_t> unk_04;
        runtime::be<uint32_t> extra_ptr;
        runtime::be<uint32_t> buffer_ptr;
        runtime::be<uint32_t> buffer_size;
        runtime::be<uint32_t> unk_14;
        runtime::be<uint32_t> length_ptr;
        runtime::be<uint32_t> unk_1C;
      }* data = reinterpret_cast<message_data*>(buffer);
      RTKRNL_DEBUG(
          "XamAppEnumerateContentAggregate({}, {:08X}, {:08X}, {:08X}, {}, "
          "{:08X}, {:08X}, {:08X})",
          (uint32_t)data->user_index, (uint32_t)data->unk_04, (uint32_t)data->extra_ptr,
          (uint32_t)data->buffer_ptr, (uint32_t)data->buffer_size, (uint32_t)data->unk_14,
          (uint32_t)data->length_ptr, (uint32_t)data->unk_1C);
      auto extra = memory_->TranslateVirtual<X_KENUMERATOR_CONTENT_AGGREGATE*>(data->extra_ptr);
      auto buffer = memory_->TranslateVirtual(data->buffer_ptr);
      auto e = kernel_state_->object_table()->LookupObject<XEnumerator>(extra->handle);
      if (!e || !buffer || !extra) {
        return X_E_INVALIDARG;
      }
      assert_true(extra->magic == kXObjSignature);
      if (data->buffer_size) {
        std::memset(buffer, 0, data->buffer_size);
      }
      uint32_t item_count = 0;
      auto result = e->WriteItems(data->buffer_ptr, buffer, &item_count);

      if (result == X_ERROR_SUCCESS && item_count >= 1) {
        if (data->length_ptr) {
          auto length_ptr = memory_->TranslateVirtual<be<uint32_t>*>(data->length_ptr);
          *length_ptr = 1;
        }
        return X_E_SUCCESS;
      }
      return X_E_NO_MORE_FILES;
    }
    case 0x00020021: {
      struct message_data {
        char unk_00[64];
        runtime::be<uint32_t> unk_40;  // KeGetCurrentProcessType() < 1 ? 1 : 0
        runtime::be<uint32_t> unk_44;  // ? output_ptr ?
        runtime::be<uint32_t> unk_48;  // ? overlapped_ptr ?
      }* data = reinterpret_cast<message_data*>(buffer);
      assert_true(buffer_length == sizeof(message_data));
      auto unk = memory_->TranslateVirtual<runtime::be<uint32_t>*>(data->unk_44);
      *unk = 0;
      RTKRNL_DEBUG("XamApp(0x00020021)('{}', {:08X}, {:08X}, {:08X})", data->unk_00,
                    (uint32_t)data->unk_40, (uint32_t)data->unk_44, (uint32_t)data->unk_48);
      return X_E_SUCCESS;
    }
    case 0x00021012: {
      RTKRNL_DEBUG("XamApp(0x00021012)");
      return X_E_SUCCESS;
    }
    case 0x00022005: {
      struct message_data {
        runtime::be<uint32_t> unk_00;  // ? output_ptr ?
        runtime::be<uint32_t> unk_04;  // ? value/jump to? ?
      }* data = reinterpret_cast<message_data*>(buffer);
      assert_true(buffer_length == sizeof(message_data));
      auto unk = memory_->TranslateVirtual<runtime::be<uint32_t>*>(data->unk_00);
      auto adr = *unk;
      RTKRNL_DEBUG("XamApp(0x00022005)(%.8X, %.8X)", (uint32_t)data->unk_00,
                    (uint32_t)data->unk_04);
      return X_E_SUCCESS;
    }
    // NUI services (Kinect library of the title, XMsgInProcessCall to app 0xFE). Without a sensor nothing ever happens, so
    // registrations succeed and are never called back; 0x2C00C / 0x2A005 / 0x2A006 (setting reads) keep failing on purpose:
    // the title then falls back on its built-in defaults.
    case 0x0002C009:  // register / unregister the identity callback (buffer: callback pointer)
    case 0x0002B004:  // NUI shutdown notification
    case 0x0002B001: {  // inactivity timer (0, 30000, 60000, 120000 ms)
      RTKRNL_DEBUG("XamApp(0x{:08X}) accepted", message);
      return X_E_SUCCESS;
    }
  }
  RTKRNL_ERROR(
      "Unimplemented XAM message app={:08X}, msg={:08X}, arg1={:08X}, "
      "arg2={:08X}",
      app_id(), message, buffer_ptr, buffer_length);
  return X_E_FAIL;
}

}  // namespace apps
}  // namespace xam
}  // namespace kernel
}  // namespace runtime
