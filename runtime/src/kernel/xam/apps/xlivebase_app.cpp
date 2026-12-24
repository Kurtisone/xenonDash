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

#include <runtime/kernel/xam/apps/xlivebase_app.h>

#include <algorithm>
#include <mutex>
#include <vector>

#include <runtime/logging.h>
#include <runtime/thread.h>

namespace runtime {
namespace kernel {
namespace xam {
using namespace runtime::system;
using namespace runtime::system::xam;
namespace apps {
using namespace runtime::system;

XLiveBaseApp::XLiveBaseApp(KernelState* kernel_state) : App(kernel_state, 0xFC) {}

// http://mb.mirage.org/bugzilla/xliveless/main.c

X_HRESULT XLiveBaseApp::DispatchMessageSync(uint32_t message, uint32_t buffer_ptr,
                                            uint32_t buffer_length) {
  // NOTE: buffer_length may be zero or valid.
  auto buffer = memory_->TranslateVirtual(buffer_ptr);
  switch (message) {
    case 0x00058003:  // démarrage et changement de fuseau (Dashboard 13604, sub_92260938)
    case 0x00058056: {
      // Services Xbox Live absents (hors ligne) : échec que l'appelant gère.
      RTKRNL_DEBUG("XLiveBase {:08X}({:08X}, {:08X}) : hors ligne", message, buffer_ptr, buffer_length);
      return X_E_FAIL;
    }
    case 0x00058004: {
      // Called on startup, seems to just return a bool in the buffer.
      assert_true(!buffer_length || buffer_length == 4);
      RTKRNL_DEBUG("XLiveBaseGetLogonId({:08X})", buffer_ptr);
      memory::store_and_swap<uint32_t>(buffer + 0, 1);  // ?
      return X_E_SUCCESS;
    }
    case 0x00058006: {
      assert_true(!buffer_length || buffer_length == 4);
      RTKRNL_DEBUG("XLiveBaseGetNatType({:08X})", buffer_ptr);
      memory::store_and_swap<uint32_t>(buffer + 0, 1);  // XONLINE_NAT_OPEN
      return X_E_SUCCESS;
    }
    case 0x00058007: {
      // Occurs if title calls XOnlineGetServiceInfo, expects dwServiceId
      // and pServiceInfo. pServiceInfo should contain pointer to
      // XONLINE_SERVICE_INFO structure.
      RTKRNL_DEBUG("CXLiveLogon::GetServiceInfo({:08X}, {:08X})", buffer_ptr, buffer_length);
      return 0x80151802;  // ERROR_CONNECTION_INVALID
    }
    case 0x0005800E: {
      // XUserMuteListQuery(dwUserIndex, XuidRemoteTalker, pfOnMuteList) (amont #760) :
      //   buffer_ptr    = { be_u32 user_index, u32 pad, be_u64 xuid, be_u32 out_result }
      //   buffer_length = pointeur invité vers le BOOL pfOnMuteList.
      // Console hors ligne : personne n'est en sourdine. Les écritures ne partent que vers des adresses invitées inscriptibles.
      RTKRNL_DEBUG("XUserMuteListQuery({:08X}, {:08X})", buffer_ptr, buffer_length);
      auto u32_writable = [this](uint32_t addr) -> bool {
        if (!addr || addr > 0xFFFFFFFCu) {
          return false;
        }
        for (uint32_t a : {addr, addr + 3}) {
          auto* heap = memory_->LookupHeap(a);
          uint32_t protect = 0;
          if (!heap || !heap->QueryProtect(a, &protect) || !(protect & memory::kMemoryProtectWrite)) {
            return false;
          }
        }
        return true;
      };
      if (u32_writable(buffer_length)) {
        memory::store_and_swap<uint32_t>(memory_->TranslateVirtual(buffer_length), 0);
      }
      if (buffer_ptr && buffer_ptr <= 0xFFFFFFECu && u32_writable(buffer_ptr + 16)) {
        memory::store_and_swap<uint32_t>(buffer + 16, 0);
      }
      return X_E_SUCCESS;
    }
    case 0x00058020: {
      // 0x00058004 is called right before this.
      // We should create a XamEnumerate-able empty list here, but I'm not
      // sure of the format.
      // buffer_length seems to be the same ptr sent to 0x00058004.
      RTKRNL_DEBUG("CXLiveFriends::Enumerate({:08X}, {:08X}) unimplemented", buffer_ptr,
                    buffer_length);
      return X_E_FAIL;
    }
    case 0x00058023: {
      RTKRNL_DEBUG(
          "CXLiveMessaging::XMessageGameInviteGetAcceptedInfo({:08X}, {:08X}) "
          "unimplemented",
          buffer_ptr, buffer_length);
      return X_E_FAIL;
    }
    case 0x00058046: {
      // Required to be successful for 4D530910 to detect signed-in profile
      // Doesn't seem to set anything in the given buffer, probably only takes
      // input
      RTKRNL_DEBUG("XLiveBaseUnk58046({:08X}, {:08X}) unimplemented", buffer_ptr, buffer_length);
      return X_E_SUCCESS;
    }
    case 0x00058037: {
      RTKRNL_DEBUG("XPresenceInitialize({:08X}, {:08X})", buffer_ptr, buffer_length);
      return X_E_SUCCESS;
    }
  }
  // Message inconnu : X_E_FAIL et un avertissement par message.
  static std::mutex warned_mutex;
  static std::vector<uint32_t> warned;
  {
    std::lock_guard lock(warned_mutex);
    if (std::find(warned.begin(), warned.end(), message) == warned.end()) {
      warned.push_back(message);
      RTKRNL_WARN("Unimplemented XLIVEBASE message app={:08X}, msg={:08X}, arg1={:08X}, arg2={:08X} (X_E_FAIL)",
                   app_id(), message, buffer_ptr, buffer_length);
    }
  }
  return X_E_FAIL;
}

}  // namespace apps
}  // namespace xam
}  // namespace kernel
}  // namespace runtime
