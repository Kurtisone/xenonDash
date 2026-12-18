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

#include <runtime/input/input.h>
#include <runtime/input/input_system.h>
#include <runtime/kernel/xam/input_injection.h>
#include <runtime/kernel/xam/private.h>
#include <runtime/logging.h>
#include <runtime/hook.h>
#include <runtime/types.h>
#include <runtime/runtime.h>
#include <runtime/system/kernel_state.h>
#include <runtime/system/xtypes.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <iterator>
#include <mutex>

#pragma GCC diagnostic ignored "-Wunused-parameter"

namespace runtime {
namespace kernel {
namespace xam {
using namespace runtime::system;

using runtime::input::X_INPUT_CAPABILITIES;
using runtime::input::X_INPUT_KEYSTROKE;
using runtime::input::X_INPUT_STATE;
using runtime::input::X_INPUT_VIBRATION;

constexpr uint32_t XINPUT_FLAG_GAMEPAD = 0x01;
constexpr uint32_t XINPUT_FLAG_ANY_USER = 1 << 30;

namespace {

constexpr size_t kMaxSyntheticInputSteps = 16;

std::atomic<bool> g_synthetic_input_active{false};
std::mutex g_synthetic_input_mutex;
std::array<SyntheticInputStep, kMaxSyntheticInputSteps> g_synthetic_input_steps{};
size_t g_synthetic_input_step_count = 0;
size_t g_synthetic_input_step_index = 0;
uint32_t g_synthetic_input_step_remaining = 0;
uint16_t g_synthetic_auto_tap_buttons = 0;
bool g_synthetic_auto_tap_enabled = false;

void QueueSyntheticInputSequenceLocked(const SyntheticInputStep* steps, size_t step_count) {
  g_synthetic_input_step_count = std::min(step_count, kMaxSyntheticInputSteps);
  g_synthetic_input_step_index = 0;
  for (size_t i = 0; i < g_synthetic_input_step_count; ++i) {
    g_synthetic_input_steps[i] = steps[i];
  }
  while (g_synthetic_input_step_count != 0 &&
         g_synthetic_input_steps[g_synthetic_input_step_count - 1].poll_count == 0) {
    --g_synthetic_input_step_count;
  }
  g_synthetic_input_step_remaining =
      g_synthetic_input_step_count ? g_synthetic_input_steps[0].poll_count : 0;
  g_synthetic_input_active.store(g_synthetic_input_step_count != 0 &&
                                     g_synthetic_input_step_remaining != 0,
                                 std::memory_order_relaxed);
}

void EnsureSyntheticAutoTapLocked() {
  if (!g_synthetic_auto_tap_enabled || g_synthetic_auto_tap_buttons == 0 ||
      g_synthetic_input_active.load(std::memory_order_relaxed)) {
    return;
  }

  const SyntheticInputStep auto_tap[] = {
      {g_synthetic_auto_tap_buttons, 5},
      {0, 15},
  };
  QueueSyntheticInputSequenceLocked(auto_tap, std::size(auto_tap));
}

void ApplySyntheticInput(X_INPUT_STATE* input_state) {
  if (!input_state) {
    return;
  }

  std::lock_guard lock(g_synthetic_input_mutex);
  EnsureSyntheticAutoTapLocked();
  if (!g_synthetic_input_active.load(std::memory_order_relaxed) ||
      g_synthetic_input_step_index >= g_synthetic_input_step_count) {
    g_synthetic_input_active.store(false, std::memory_order_relaxed);
    return;
  }

  const auto& step = g_synthetic_input_steps[g_synthetic_input_step_index];
  if (step.buttons != 0 || step.left_trigger != 0 || step.right_trigger != 0) {
    input_state->gamepad.buttons =
        static_cast<uint16_t>(static_cast<uint16_t>(input_state->gamepad.buttons) | step.buttons);
    input_state->gamepad.left_trigger =
        std::max(input_state->gamepad.left_trigger, step.left_trigger);
    input_state->gamepad.right_trigger =
        std::max(input_state->gamepad.right_trigger, step.right_trigger);
    input_state->packet_number =
        static_cast<uint32_t>(static_cast<uint32_t>(input_state->packet_number) + 1);
  }

  if (g_synthetic_input_step_remaining > 0) {
    --g_synthetic_input_step_remaining;
  }

  while (g_synthetic_input_step_remaining == 0) {
    ++g_synthetic_input_step_index;
    if (g_synthetic_input_step_index >= g_synthetic_input_step_count) {
      g_synthetic_input_active.store(false, std::memory_order_relaxed);
      return;
    }
    g_synthetic_input_step_remaining =
        g_synthetic_input_steps[g_synthetic_input_step_index].poll_count;
  }
}

bool PopSyntheticKeystroke(X_INPUT_KEYSTROKE* out_keystroke) {
  (void)out_keystroke;
  return false;
}

}  // namespace

void QueueSyntheticInput(uint16_t buttons, uint32_t poll_count) {
  SyntheticInputStep step{buttons, poll_count};
  QueueSyntheticInputSequence(&step, 1);
}

void QueueSyntheticInput(uint16_t buttons, uint8_t left_trigger, uint8_t right_trigger,
                         uint32_t poll_count) {
  SyntheticInputStep step{buttons, poll_count, left_trigger, right_trigger};
  QueueSyntheticInputSequence(&step, 1);
}

void QueueSyntheticInputSequence(const SyntheticInputStep* steps, size_t step_count) {
  if (!steps || step_count == 0) {
    return;
  }

  std::lock_guard lock(g_synthetic_input_mutex);
  QueueSyntheticInputSequenceLocked(steps, step_count);
}

void SetSyntheticAutoTap(uint16_t buttons, bool enabled) {
  std::lock_guard lock(g_synthetic_input_mutex);
  g_synthetic_auto_tap_buttons = buttons;
  g_synthetic_auto_tap_enabled = enabled && buttons != 0;
}

void ClearSyntheticInput() {
  std::lock_guard lock(g_synthetic_input_mutex);
  g_synthetic_input_step_count = 0;
  g_synthetic_input_step_index = 0;
  g_synthetic_input_step_remaining = 0;
  g_synthetic_auto_tap_buttons = 0;
  g_synthetic_auto_tap_enabled = false;
  g_synthetic_input_active.store(false, std::memory_order_relaxed);
}

runtime::input::InputSystem* input_system() {
  return static_cast<runtime::input::InputSystem*>(RT_KERNEL_STATE()->emulator()->input_system());
}

void XamResetInactivity_entry() {
  // Do we need to do anything?
}

u32 XamEnableInactivityProcessing_entry(u32 unk, u32 enable) {
  return X_ERROR_SUCCESS;
}

// https://msdn.microsoft.com/en-us/library/windows/desktop/microsoft.directx_sdk.reference.xinputgetcapabilities(v=vs.85).aspx
u32 XamInputGetCapabilities_entry(u32 user_index, u32 flags, ppc_ptr_t<X_INPUT_CAPABILITIES> caps) {
  RTKRNL_TRACE("[XAM] XamInputGetCapabilities called: user={}, flags=0x{:X}", (uint32_t)user_index,
                (uint32_t)flags);
  if (!caps) {
    return X_ERROR_BAD_ARGUMENTS;
  }

  if ((flags & 0xFF) && (flags & XINPUT_FLAG_GAMEPAD) == 0) {
    // Ignore any query for other types of devices.
    return X_ERROR_DEVICE_NOT_CONNECTED;
  }

  uint32_t actual_user_index = user_index;
  if ((actual_user_index & 0xFF) == 0xFF || (flags & XINPUT_FLAG_ANY_USER)) {
    // Always pin user to 0.
    actual_user_index = 0;
  }

  auto* is = input_system();
  return is->GetCapabilities(actual_user_index, flags, caps);
}

u32 XamInputGetCapabilitiesEx_entry(u32 unk, u32 user_index, u32 flags,
                                    ppc_ptr_t<X_INPUT_CAPABILITIES> caps) {
  if (!caps) {
    return X_ERROR_BAD_ARGUMENTS;
  }

  if ((flags & 0xFF) && (flags & XINPUT_FLAG_GAMEPAD) == 0) {
    // Ignore any query for other types of devices.
    return X_ERROR_DEVICE_NOT_CONNECTED;
  }

  uint32_t actual_user_index = user_index;
  if ((actual_user_index & 0xFF) == 0xFF || (flags & XINPUT_FLAG_ANY_USER)) {
    // Always pin user to 0.
    actual_user_index = 0;
  }

  (void)unk;  // Unused in this implementation
  auto* is = input_system();
  return is->GetCapabilities(actual_user_index, flags, caps);
}

// https://msdn.microsoft.com/en-us/library/windows/desktop/microsoft.directx_sdk.reference.xinputgetstate(v=vs.85).aspx
u32 XamInputGetState_entry(u32 user_index, u32 flags, ppc_ptr_t<X_INPUT_STATE> input_state) {
  // Games call this with a NULL state ptr, probably as a query.
  static int call_count = 0;
  if (++call_count <= 5) {
    RTKRNL_TRACE("[XAM] XamInputGetState called: user={}, flags=0x{:X}", (uint32_t)user_index,
                  (uint32_t)flags);
  }

  if ((flags & 0xFF) && (flags & XINPUT_FLAG_GAMEPAD) == 0) {
    // Ignore any query for other types of devices.
    return X_ERROR_DEVICE_NOT_CONNECTED;
  }

  uint32_t actual_user_index = user_index;
  if ((actual_user_index & 0xFF) == 0xFF || (flags & XINPUT_FLAG_ANY_USER)) {
    // Always pin user to 0.
    actual_user_index = 0;
  }

  auto* is = input_system();
  const u32 result = is->GetState(actual_user_index, input_state);
  if (result == X_ERROR_SUCCESS) {
    ApplySyntheticInput(input_state);
  }
  return result;
}

// https://msdn.microsoft.com/en-us/library/windows/desktop/microsoft.directx_sdk.reference.xinputsetstate(v=vs.85).aspx
u32 XamInputSetState_entry(u32 user_index, u32 unk, ppc_ptr_t<X_INPUT_VIBRATION> vibration) {
  if (!vibration) {
    return X_ERROR_BAD_ARGUMENTS;
  }

  uint32_t actual_user_index = user_index;
  if ((user_index & 0xFF) == 0xFF) {
    // Always pin user to 0.
    actual_user_index = 0;
  }

  (void)unk;  // Unused in this implementation
  auto* is = input_system();
  return is->SetState(actual_user_index, vibration);
}

namespace {

// Prend la prochaine touche. Avec ANY_USER, interroge les utilisateurs 0 à 3 dans l'ordre et
// renvoie le premier qui en a une (user_index reçoit alors cet utilisateur). Sinon, 0xFF vaut 0.
// Portage partiel de runtime 90888a9b : la sélection de périphériques par flags (clavier/manette)
// n'est pas portée, nos pilotes ne distinguent pas les sources.
u32 TakeKeystroke(uint32_t& user_index, uint32_t flags, X_INPUT_KEYSTROKE* keystroke) {
  *keystroke = {};
  auto* is = input_system();
  if (flags & XINPUT_FLAG_ANY_USER) {
    X_RESULT worst = X_ERROR_DEVICE_NOT_CONNECTED;
    for (uint32_t candidate = 0; candidate < 4; ++candidate) {
      if (candidate == 0 && PopSyntheticKeystroke(keystroke)) {
        user_index = 0;
        return X_ERROR_SUCCESS;
      }
      X_RESULT result = is->GetKeystroke(candidate, flags, keystroke);
      if (result == X_ERROR_SUCCESS) {
        user_index = candidate;
        return result;
      }
      if (result == X_ERROR_EMPTY) {
        worst = X_ERROR_EMPTY;
      }
    }
    return worst;
  }
  uint32_t actual_user_index = user_index;
  if ((actual_user_index & 0xFF) == 0xFF) {
    // Always pin user to 0.
    actual_user_index = 0;
  }
  if (actual_user_index == 0 && PopSyntheticKeystroke(keystroke)) {
    return X_ERROR_SUCCESS;
  }
  return is->GetKeystroke(actual_user_index, flags, keystroke);
}

}  // namespace

// https://msdn.microsoft.com/en-us/library/windows/desktop/microsoft.directx_sdk.reference.xinputgetkeystroke(v=vs.85).aspx
u32 XamInputGetKeystroke_entry(u32 user_index, u32 flags, ppc_ptr_t<X_INPUT_KEYSTROKE> keystroke) {
  // user index = index or XUSER_INDEX_ANY
  // flags = XINPUT_FLAG_GAMEPAD (| _ANYUSER | _ANYDEVICE)
  if (!keystroke) {
    return X_ERROR_BAD_ARGUMENTS;
  }

  if ((flags & 0xFF) && (flags & XINPUT_FLAG_GAMEPAD) == 0) {
    // Ignore any query for other types of devices.
    return X_ERROR_DEVICE_NOT_CONNECTED;
  }

  return TakeKeystroke(user_index, flags, keystroke);
}

// Same as non-ex, just takes a pointer to user index. Writes the user back only with ANY_USER.
u32 XamInputGetKeystrokeEx_entry(mapped_u32 user_index_ptr, u32 flags,
                                 ppc_ptr_t<X_INPUT_KEYSTROKE> keystroke) {
  if (!keystroke) {
    return X_ERROR_BAD_ARGUMENTS;
  }

  if ((flags & 0xFF) && (flags & XINPUT_FLAG_GAMEPAD) == 0) {
    // Ignore any query for other types of devices.
    return X_ERROR_DEVICE_NOT_CONNECTED;
  }

  uint32_t user_index = *user_index_ptr;
  u32 result = TakeKeystroke(user_index, flags, keystroke);
  if (result == X_ERROR_SUCCESS && (flags & XINPUT_FLAG_ANY_USER)) {
    *user_index_ptr = user_index;
  }
  return result;
}

i32 XamUserGetDeviceContext_entry(u32 user_index, u32 unk, mapped_u32 out_ptr) {
  // Games check the result - usually with some masking.
  // If this function fails they assume zero, so let's fail AND
  // set zero just to be safe.
  *out_ptr = 0;
  if (!user_index || (user_index & 0xFF) == 0xFF) {
    return X_E_SUCCESS;
  } else {
    return X_E_DEVICE_NOT_CONNECTED;
  }
}

}  // namespace xam
}  // namespace kernel
}  // namespace runtime

RT_EXPORT(__imp__XamResetInactivity, runtime::kernel::xam::XamResetInactivity_entry)
RT_EXPORT(__imp__XamEnableInactivityProcessing,
           runtime::kernel::xam::XamEnableInactivityProcessing_entry)
RT_EXPORT(__imp__XamInputGetCapabilities, runtime::kernel::xam::XamInputGetCapabilities_entry)
RT_EXPORT(__imp__XamInputGetCapabilitiesEx, runtime::kernel::xam::XamInputGetCapabilitiesEx_entry)
RT_EXPORT(__imp__XamInputGetState, runtime::kernel::xam::XamInputGetState_entry)
RT_EXPORT(__imp__XamInputSetState, runtime::kernel::xam::XamInputSetState_entry)
RT_EXPORT(__imp__XamInputGetKeystroke, runtime::kernel::xam::XamInputGetKeystroke_entry)
RT_EXPORT(__imp__XamInputGetKeystrokeEx, runtime::kernel::xam::XamInputGetKeystrokeEx_entry)
RT_EXPORT(__imp__XamUserGetDeviceContext, runtime::kernel::xam::XamUserGetDeviceContext_entry)

RT_EXPORT_STUB(__imp__XamInputControl);
RT_EXPORT_STUB(__imp__XamInputEnableAutobind);
RT_EXPORT_STUB(__imp__XamInputGetDeviceStats);
RT_EXPORT_STUB(__imp__XamInputGetFailedConnectionOrBind);
RT_EXPORT_STUB(__imp__XamInputGetKeyLocks);
RT_EXPORT_STUB(__imp__XamInputGetKeystrokeHud);
RT_EXPORT_STUB(__imp__XamInputGetKeystrokeHudEx);
RT_EXPORT_STUB(__imp__XamInputGetUserVibrationLevel);
RT_EXPORT_STUB(__imp__XamInputNonControllerGetRaw);
RT_EXPORT_STUB(__imp__XamInputNonControllerGetRawEx);
RT_EXPORT_STUB(__imp__XamInputNonControllerSetRaw);
RT_EXPORT_STUB(__imp__XamInputNonControllerSetRawEx);
RT_EXPORT_STUB(__imp__XamInputRawState);
RT_EXPORT_STUB(__imp__XamInputResetLayoutKeyboard);
RT_EXPORT_STUB(__imp__XamInputSendStayAliveRequest);
RT_EXPORT_STUB(__imp__XamInputSendXenonButtonPress);
RT_EXPORT_STUB(__imp__XamInputSetKeyLocks);
RT_EXPORT_STUB(__imp__XamInputSetKeyboardTranslationHud);
RT_EXPORT_STUB(__imp__XamInputSetLayoutKeyboard);
RT_EXPORT_STUB(__imp__XamInputSetMinMaxAuthDelay);
RT_EXPORT_STUB(__imp__XamInputSetTextMessengerIndicator);
RT_EXPORT_STUB(__imp__XamInputToggleKeyLocks);
