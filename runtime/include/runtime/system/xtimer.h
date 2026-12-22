#pragma once
/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2013 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 *
 * @modified    Tom Clay, 2026 - Adapted for Runtime runtime
 */

#include <mutex>

#include <runtime/system/xobject.h>
#include <runtime/system/xtypes.h>
#include <runtime/thread.h>

namespace runtime::system {

struct XDPC;

struct X_KTIMER {
  X_DISPATCH_HEADER header;         // 0x0
  runtime::be<uint64_t> due_time;       // 0x10
  X_LIST_ENTRY table_bucket_entry;  // 0x18
  TypedGuestPointer<XDPC> dpc;      // 0x20
  runtime::be<uint32_t> period;         // 0x24
};
static_assert_size(X_KTIMER, 0x28);

class XThread;

class XTimer : public XObject {
 public:
  static const XObject::Type kObjectType = XObject::Type::Timer;

  explicit XTimer(KernelState* kernel_state);
  ~XTimer() override;

  void Initialize(uint32_t timer_type);

  X_STATUS SetTimer(int64_t due_time, uint32_t period_ms, uint32_t routine, uint32_t routine_arg,
                    bool resume);
  X_STATUS Cancel();

 protected:
  runtime::thread::WaitHandle* GetWaitHandle() override { return timer_.get(); }

 private:
  std::mutex set_mutex_;                 // deux fils peuvent armer la même minuterie ; le rappel ne le prend pas
  object_ref<XThread> callback_thread_;  // retenu : la minuterie peut survivre au fil qui l'a armée
  uint32_t callback_routine_ = 0;
  uint32_t callback_routine_arg_ = 0;

  // En dernier, donc détruite en premier : son rappel, qu'elle attend alors, lit les champs ci-dessus.
  std::unique_ptr<runtime::thread::Timer> timer_;
};

}  // namespace runtime::system
