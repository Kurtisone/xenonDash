/**
 * @file        system/function_dispatcher.cpp
 * @brief       Guest function dispatch coordinator for recompiled code
 *
 * @copyright   Copyright (c) 2026 Tom Clay <tomc@tctechstuff.com>
 *              All rights reserved.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 *
 * @remarks     Derived from Xenia's exec::Processor (Ben Vanik, 2020).
 *              Stripped of emulation-era dead code and renamed to reflect its
 *              role as a function dispatch table rather than a CPU emulator.
 */

#include <mutex>
#include <set>

#include <runtime/assert.h>
#include <runtime/dbg.h>
#include <runtime/logging.h>
#include <runtime/perf/counter.h>
#include <runtime/memory.h>
#include <runtime/memory/utils.h>
#include <runtime/ppc/context.h>
#include <runtime/runtime.h>
#include <runtime/system/function_dispatcher.h>
#include <runtime/system/guest_exception.h>
#include <runtime/system/thread_state.h>
#include <runtime/system/xmemory.h>

namespace runtime::exec {

namespace {

FunctionDispatcher* GetBoundFunctionDispatcher() {
  Runtime* runtime = Runtime::instance();
  return runtime ? runtime->function_dispatcher() : nullptr;
}

}  // namespace

// Non fatal (banc 2026-11-21) : les appels indirects vers 0 viennent de notre environnement
// incomplet (vtable d'un sous-objet de tâche jamais construite côté invité, etc.), pas d'un
// bug du code invité. Abandonner le processus entier pour un appel de destructeur raté figeait
// le Dashboard (« freeze » de la sortie de Game Library sur machine). On rend 0 et on reprend
// après le bctrl — Execute() traite déjà l'absence de fonction sans fatal.
static void InvalidFunctionTrap(PPCContext& ctx, uint8_t* base) {
  ctx.r3.u64 = 0;
  const uint32_t target = ctx.last_indirect_target, lr = static_cast<uint32_t>(ctx.lr);
  // Chaque couple (cible, appelant) est journalisé une fois, avec sa pile invitée ; ensuite il est
  // seulement compté (un jeu qui appelle à chaque image écrivait 574 Mo de journal par partie).
  // tools/recipe_build.py lit les cibles dans ces lignes pour la prochaine recompilation.
  static std::mutex mutex;
  static std::set<uint64_t> sites;
  static uint64_t traps = 0;
  {
    std::lock_guard<std::mutex> lock(mutex);
    ++traps;
    if (sites.size() >= 4096 || !sites.insert(uint64_t(target) << 32 | lr).second) {
      if (traps % 10000 == 0) {
        RTSYS_WARN("[trap] {} appels indirects non enregistres ignores, {} sites distincts ; dernier 0x{:08X} (lr=0x{:08X})",
                   traps, sites.size(), target, lr);
      }
      return;
    }
  }
  // Skate2Port: walk the guest back chain (saved LR sits 8 bytes below each
  // caller frame) so crashes can be traced to their call sites.
  RTSYS_ERROR("Unregistered call to 0x{:08X} (lr=0x{:08X}), guest backtrace:", target, lr);
  uint32_t sp = ctx.r1.u32;
  for (int depth = 0; depth < 16 && sp; ++depth) {
    uint32_t caller_sp = runtime::memory::load_and_swap<uint32_t>(base + sp);
    if (!caller_sp || caller_sp <= sp) break;
    uint32_t saved_lr = runtime::memory::load_and_swap<uint32_t>(base + caller_sp - 8);
    RTSYS_ERROR("  guest frame {}: sp=0x{:08X} lr=0x{:08X}", depth, caller_sp, saved_lr);
    if (!saved_lr) break;  // thread entry: the next frame is unmapped
    sp = caller_sp;
  }
}

PPCFunc* ResolveIndirectFunction(uint32_t guest_address) {
  FunctionDispatcher* dispatcher = GetBoundFunctionDispatcher();
  if (!dispatcher) {
    return &InvalidFunctionTrap;
  }

  if (PPCFunc* func = dispatcher->GetFunction(guest_address)) {
    return func;
  }

  return &InvalidFunctionTrap;
}

FunctionDispatcher::FunctionDispatcher(runtime::memory::Memory* memory, ExportResolver* export_resolver)
    : memory_(memory), export_resolver_(export_resolver) {}

FunctionDispatcher::~FunctionDispatcher() = default;

bool FunctionDispatcher::Execute(ThreadState* thread_state, uint32_t address) {
  SCOPE_profile_cpu_f("cpu");
  PROFILE_FUNCTION_DISPATCHED();

  PPCFunc* fn = GetFunction(address);
  if (!fn) {
    RTCPU_ERROR("Execute({:08X}): function not in function table", address);
    return false;
  }

  auto* ctx = thread_state->context();
  auto* previous_thread_state = ThreadState::Get();

  // Rebind the active guest thread for cross-module callbacks. Restored too when a guest exception
  // (ppc::GuestUnwind) crosses this call.
  struct Rebind {
    ThreadState* previous;
    ~Rebind() { ThreadState::Bind(previous); }
  } rebind{previous_thread_state};
  ThreadState::Bind(thread_state);

  // Pad out stack a bit, as some games seem to overwrite the caller by about 16 to 32b.
  using Record = system::GuestCallRecord;
  const uint64_t previous_r1 = ctx->r1.u64, previous_lr = ctx->lr;
  ctx->r1.u64 -= Record::kGap;
  ctx->lr = Record::kReturn;

  // The gap also says who called, for the guest stack walk.
  auto* record = memory_->TranslateVirtual<Record*>(ctx->r1.u32 + Record::kOffset);
  *record = {};
  record->magic = Record::kMagic;
  record->caller_lr = static_cast<uint32_t>(previous_lr);
  record->caller_r1 = static_cast<uint32_t>(previous_r1);

  fn(*ctx, memory_->virtual_membase());

  ctx->lr = previous_lr;
  ctx->r1.u64 += Record::kGap;

  return true;
}

uint64_t FunctionDispatcher::Execute(ThreadState* thread_state, uint32_t address, uint64_t args[],
                                     size_t arg_count) {
  SCOPE_profile_cpu_f("cpu");

  auto* ctx = thread_state->context();

  if (arg_count > 0)
    ctx->r3.u64 = args[0];
  if (arg_count > 1)
    ctx->r4.u64 = args[1];
  if (arg_count > 2)
    ctx->r5.u64 = args[2];
  if (arg_count > 3)
    ctx->r6.u64 = args[3];
  if (arg_count > 4)
    ctx->r7.u64 = args[4];
  if (arg_count > 5)
    ctx->r8.u64 = args[5];
  if (arg_count > 6)
    ctx->r9.u64 = args[6];
  if (arg_count > 7)
    ctx->r10.u64 = args[7];

  // FIXME: stack-arg path assumes 32-bit values; 64-bit and float args are wrong.
  if (arg_count > 8) {
    auto stack_arg_base =
        memory_->TranslateVirtual(static_cast<uint32_t>(ctx->r1.u64) + 0x54 - (64 + 112));
    for (size_t i = 8; i < arg_count; i++) {
      memory::store_and_swap<uint32_t>(stack_arg_base + ((i - 8) * 8),
                                       static_cast<uint32_t>(args[i]));
    }
  }

  if (!Execute(thread_state, address)) {
    return 0xDEADBABE;
  }
  return ctx->r3.u64;
}

uint64_t FunctionDispatcher::ExecuteTrap(ThreadState* thread_state, uint32_t address,
                                         uint64_t args[], size_t arg_count) {
  auto* ctx = thread_state->context();
  PPCContext saved = *ctx;

  uint64_t result = Execute(thread_state, address, args, arg_count);

  *ctx = saved;
  ctx->fpscr.restoreGuestBits(saved.fpscr.csr);
  return result;
}

uint64_t FunctionDispatcher::ExecuteInterrupt(ThreadState* thread_state, uint32_t address,
                                              uint64_t args[], size_t arg_count) {
  SCOPE_profile_cpu_f("cpu");
  PROFILE_INTERRUPT_DISPATCHED();

  // ISR (GPU interrupt): the guest sees "interrupts off" (mtmsrd) as the global critical region,
  // so an interrupt body runs under it and never overlaps a guest section with interrupts off.
  auto global_lock = global_critical_region_.Acquire();
  return ExecuteInterruptBody(thread_state, address, args, arg_count);
}

uint64_t FunctionDispatcher::ExecuteDpc(ThreadState* thread_state, uint32_t address,
                                        uint64_t args[], size_t arg_count) {
  SCOPE_profile_cpu_f("cpu");
  PROFILE_INTERRUPT_DISPATCHED();

  // DPC (DISPATCH_LEVEL): NOT under the global critical region. On the console a DPC runs on a CPU
  // of its own and interrupts-off only masks the local CPU; the spin locks it takes (XNet timer DPC
  // 8192F3D0 on 81C21710) are held by guest threads that may be waiting for this region at an
  // mtmsrd section (closesocket sub_819117B8): holding it here deadlocked (xam_recompile.md
  // « Network »). A DPC body entering an mtmsrd section still takes the region itself, as a thread.
  return ExecuteInterruptBody(thread_state, address, args, arg_count);
}

uint64_t FunctionDispatcher::ExecuteInterruptBody(ThreadState* thread_state, uint32_t address,
                                                  uint64_t args[], size_t arg_count) {
  auto* ctx = thread_state->context();
  assert_true(arg_count <= 5);

  if (arg_count > 0)
    ctx->r3.u64 = args[0];
  if (arg_count > 1)
    ctx->r4.u64 = args[1];
  if (arg_count > 2)
    ctx->r5.u64 = args[2];
  if (arg_count > 3)
    ctx->r6.u64 = args[3];
  if (arg_count > 4)
    ctx->r7.u64 = args[4];

  // TLS ptr must be zero during interrupts. Some games check this and early-exit
  // routines when under interrupts.
  auto pcr_address = memory_->TranslateVirtual(static_cast<uint32_t>(ctx->r13.u64));
  uint32_t old_tls_ptr = memory::load_and_swap<uint32_t>(pcr_address);
  memory::store_and_swap<uint32_t>(pcr_address, 0);
  struct RestoreTls {
    uint8_t* pcr;
    uint32_t tls;
    ~RestoreTls() { memory::store_and_swap<uint32_t>(pcr, tls); }
  } restore_tls{pcr_address, old_tls_ptr};

  if (!Execute(thread_state, address)) {
    return 0xDEADBABE;
  }

  return ctx->r3.u64;
}

// runtime function table management

bool FunctionDispatcher::InitializeFunctionTable(uint32_t code_base, uint32_t code_size,
                                                 uint32_t image_base, uint32_t image_size,
                                                 uint32_t table_base, bool is_entrypoint) {
  std::lock_guard<std::recursive_mutex> lock(dispatch_mutex_);

  if (is_entrypoint && entrypoint_code_base_ != 0) {
    RTLOG_ERROR("InitializeFunctionTable: entrypoint already registered at {:08X}",
                 entrypoint_code_base_);
    return false;
  }

  if (table_base == 0) {
    table_base = image_base + image_size;
  }
  const uint32_t table_size = (code_size + kThunkReserveSize) * 2;
  const uint32_t code_span = code_size + kThunkReserveSize;

  // Le code est inclus dans l'image : seules les paires image/table, table/code et code/code
  // sont comparées. Le recouvrement est vérifié en adresses physiques (tas 0x8/0x9 aliasés).
  if (runtime::memory::GuestRangesOverlap(table_base, table_size, image_base, image_size)) {
    RTLOG_ERROR("InitializeFunctionTable: table [{:08X}, {:08X}) overlaps the image [{:08X}, {:08X}) "
                 "of module {:08X}",
                 table_base, table_base + table_size, image_base, image_base + image_size,
                 code_base);
    return false;
  }
  for (const auto& existing : module_tables_) {
    const uint32_t existing_table_size = (existing.code_size + kThunkReserveSize) * 2;
    const uint32_t existing_code_span = existing.code_size + kThunkReserveSize;
    const bool clash =
        runtime::memory::GuestRangesOverlap(image_base, image_size, existing.image_base,
                                        existing.image_size) ||
        runtime::memory::GuestRangesOverlap(image_base, image_size, existing.table_base,
                                        existing_table_size) ||
        runtime::memory::GuestRangesOverlap(table_base, table_size, existing.image_base,
                                        existing.image_size) ||
        runtime::memory::GuestRangesOverlap(table_base, table_size, existing.table_base,
                                        existing_table_size) ||
        runtime::memory::GuestRangesOverlap(table_base, table_size, existing.code_base,
                                        existing_code_span) ||
        runtime::memory::GuestRangesOverlap(code_base, code_span, existing.table_base,
                                        existing_table_size) ||
        runtime::memory::GuestRangesOverlap(code_base, code_span, existing.code_base,
                                        existing_code_span);
    if (clash) {
      RTLOG_ERROR(
          "InitializeFunctionTable: module {:08X} (image [{:08X}, {:08X}), table [{:08X}, {:08X})) "
          "overlaps module {:08X} (image [{:08X}, {:08X}), table [{:08X}, {:08X}))",
          code_base, image_base, image_base + image_size, table_base, table_base + table_size,
          existing.code_base, existing.image_base, existing.image_base + existing.image_size,
          existing.table_base, existing.table_base + existing_table_size);
      return false;
    }
  }

  if (!memory_->InitializeFunctionTable(code_base, code_size, image_base, image_size,
                                        table_base)) {
    RTLOG_ERROR("Failed to initialize guest memory function table at {:08X}", table_base);
    return false;
  }

  module_tables_.push_back({
      .code_base = code_base,
      .code_size = code_size,
      .image_base = image_base,
      .image_size = image_size,
      .table_base = table_base,
      .next_thunk_address = code_base + code_size,
      .thunk_limit = code_base + code_size + kThunkReserveSize,
  });

  if (is_entrypoint) {
    entrypoint_code_base_ = code_base;
  }

  RTLOG_INFO(
      "Function table initialized for module: code={:08X}-{:08X}, image={:08X}-{:08X}, "
      "table={:08X}",
      code_base, code_base + code_size, image_base, image_base + image_size, table_base);
  return true;
}

FunctionDispatcher::ModuleTableInfo* FunctionDispatcher::FindModuleByAddress(
    uint32_t guest_address) {
  for (auto& mod : module_tables_) {
    if (guest_address >= mod.code_base && guest_address < mod.thunk_limit) {
      return &mod;
    }
  }
  return nullptr;
}

uint32_t FunctionDispatcher::FindCallerModuleBase(uint32_t guest_address) {
  std::lock_guard<std::recursive_mutex> lock(dispatch_mutex_);
  if (auto* mod = FindModuleByAddress(guest_address)) {
    return mod->code_base;
  }
  return 0;
}

uint32_t FunctionDispatcher::FindImageBase(uint32_t guest_address) {
  std::lock_guard<std::recursive_mutex> lock(dispatch_mutex_);
  auto* mod = FindModuleByAddress(guest_address);
  return mod && guest_address < mod->code_base + mod->code_size ? mod->image_base : 0;
}

bool FunctionDispatcher::SetFunction(uint32_t guest_address, ::PPCFunc* func) {
  std::lock_guard<std::recursive_mutex> lock(dispatch_mutex_);
  assert_true(!module_tables_.empty());

  if (!FindModuleByAddress(guest_address)) {
    RTLOG_ERROR("SetFunction: address {:08X} outside all registered module ranges", guest_address);
    return false;
  }

  function_table_[guest_address] = func;

  if (!memory_->SetFunction(guest_address, func)) {
    RTLOG_ERROR("SetFunction: dispatcher / Memory module-table state out of sync at {:08X}",
                 guest_address);
    function_table_.erase(guest_address);
    return false;
  }

  if (recording_) {
    recording_addresses_.push_back(guest_address);
  }
  return true;
}

::PPCFunc* FunctionDispatcher::GetFunction(uint32_t guest_address) {
  std::lock_guard<std::recursive_mutex> lock(dispatch_mutex_);
  auto it = function_table_.find(guest_address);
  if (it != function_table_.end()) {
    return it->second;
  }
  return nullptr;
}

uint32_t FunctionDispatcher::AllocateThunk(::PPCFunc* func, uint32_t caller_address) {
  std::lock_guard<std::recursive_mutex> lock(dispatch_mutex_);
  auto* mod = FindModuleByAddress(caller_address);
  if (!mod) {
    if (caller_address != 0) {
      RTLOG_ERROR("AllocateThunk: caller_address {:08X} not in any registered module",
                   caller_address);
      return 0;
    }
    if (entrypoint_code_base_ == 0) {
      RTLOG_ERROR("AllocateThunk: caller_address=0 but no entrypoint registered");
      return 0;
    }
    mod = FindModuleByAddress(entrypoint_code_base_);
    if (!mod) {
      RTLOG_ERROR("AllocateThunk: entrypoint code_base {:08X} not in module_tables_",
                   entrypoint_code_base_);
      return 0;
    }
  }

  if (mod->next_thunk_address >= mod->thunk_limit) {
    RTLOG_ERROR("Thunk address space exhausted for module at {:08X}", mod->code_base);
    return 0;
  }
  uint32_t addr = mod->next_thunk_address;
  mod->next_thunk_address += 4;
  if (!SetFunction(addr, func)) {
    mod->next_thunk_address -= 4;
    return 0;
  }
  return addr;
}

void FunctionDispatcher::RegisterModule(const std::string& module_id, uint32_t code_base,
                                        RegisterFn register_func) {
  std::lock_guard<std::recursive_mutex> lock(dispatch_mutex_);
  if (recording_) {
    RT_FATAL("RegisterModule called while already recording (re-entrancy)");
    return;
  }

  if (module_addresses_.find(module_id) != module_addresses_.end()) {
    RTLOG_WARN("RegisterModule: '{}' is already registered; cleaning up prior batch", module_id);
    UnregisterModule(module_id);
  }

  RTLOG_INFO("Registering module: {} (code_base={:08X})", module_id, code_base);

  recording_addresses_.clear();
  recording_ = true;

  struct RecordingGuard {
    FunctionDispatcher* self;
    ~RecordingGuard() {
      self->recording_ = false;
      self->recording_addresses_.clear();
    }
  } guard{this};

  register_func(this);

  ModuleRegistration reg;
  reg.code_base = code_base;
  reg.addresses = std::move(recording_addresses_);

  size_t count = reg.addresses.size();
  module_addresses_[module_id] = std::move(reg);

  RTLOG_INFO("Module '{}' registered {} functions", module_id, count);
}

std::optional<std::pair<uint32_t, uint32_t>> FunctionDispatcher::UnregisterModule(
    const std::string& module_id) {
  std::lock_guard<std::recursive_mutex> lock(dispatch_mutex_);
  auto it = module_addresses_.find(module_id);
  if (it == module_addresses_.end()) {
    RTLOG_WARN("UnregisterModule: module '{}' not found", module_id);
    return std::nullopt;
  }

  RTLOG_INFO("Unregistering module: {} ({} functions)", module_id, it->second.addresses.size());

  auto table_it = std::find_if(module_tables_.begin(), module_tables_.end(),
                               [code_base = it->second.code_base](const ModuleTableInfo& mti) {
                                 return mti.code_base == code_base;
                               });

  for (uint32_t addr : it->second.addresses) {
    function_table_.erase(addr);
    memory_->SetFunction(addr, nullptr);
  }

  std::optional<std::pair<uint32_t, uint32_t>> cleared_range;
  if (table_it != module_tables_.end()) {
    uint32_t pool_start = table_it->code_base + table_it->code_size;
    uint32_t pool_end = table_it->next_thunk_address;
    for (uint32_t addr = pool_start; addr < pool_end; addr += 4) {
      function_table_.erase(addr);
      memory_->SetFunction(addr, nullptr);
    }
    cleared_range = std::make_pair(pool_start, pool_end);

    if (table_it->code_base == entrypoint_code_base_) {
      entrypoint_code_base_ = 0;
    }
    memory_->DestroyFunctionTable(table_it->code_base);
    module_tables_.erase(table_it);
  }

  module_addresses_.erase(it);

  return cleared_range;
}

std::optional<std::pair<uint32_t, uint32_t>> FunctionDispatcher::UnregisterEntrypoint() {
  std::lock_guard<std::recursive_mutex> lock(dispatch_mutex_);
  if (entrypoint_code_base_ == 0) {
    return std::nullopt;
  }
  auto table_it = std::find_if(module_tables_.begin(), module_tables_.end(),
                               [this](const ModuleTableInfo& mti) {
                                 return mti.code_base == entrypoint_code_base_;
                               });
  if (table_it == module_tables_.end()) {
    entrypoint_code_base_ = 0;
    return std::nullopt;
  }
  // Tout ce qui est enregistré dans [code_base, thunk_limit) : les fonctions de l'image et les thunks alloués après coup.
  const uint32_t lo = table_it->code_base;
  const uint32_t hi = table_it->thunk_limit;
  size_t count = 0;
  for (auto it = function_table_.begin(); it != function_table_.end();) {
    if (it->first >= lo && it->first < hi) {
      memory_->SetFunction(it->first, nullptr);
      it = function_table_.erase(it);
      ++count;
    } else {
      ++it;
    }
  }
  RTLOG_INFO("Unregistering entrypoint image {:08X} ({} functions)", lo, count);
  const auto cleared_range =
      std::make_pair(table_it->code_base + table_it->code_size, table_it->next_thunk_address);
  memory_->DestroyFunctionTable(table_it->code_base);
  module_tables_.erase(table_it);
  entrypoint_code_base_ = 0;
  return cleared_range;
}

}  // namespace runtime::exec
