/**
 * @file        tests/unit/system/function_dispatcher_test.cpp
 * @brief       Unit tests for thunk allocation, unregister cleanup, and trap-frame dispatch
 *
 * @copyright   Copyright (c) 2026 Tom Clay <tomc@tctechstuff.com>
 *              All rights reserved.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <chrono>
#include <mutex>
#include <thread>

#include <runtime/logging.h>
#include <runtime/math.h>
#include <runtime/ppc/context.h>
#include <runtime/system/export_resolver.h>
#include <runtime/system/function_dispatcher.h>
#include <runtime/system/thread_state.h>
#include <runtime/system/xmemory.h>
#include <runtime/thread/mutex.h>

#include "test_memory.h"

namespace {

using runtime::testing::GetTestMemory;

void DummyFn(PPCContext&, uint8_t*) {}

}  // namespace

TEST_CASE("FunctionDispatcher: caller_address routes thunk to caller's module pool",
          "[runtime][dispatcher]") {
  auto& memory = GetTestMemory();
  runtime::exec::ExportResolver resolver;
  runtime::exec::FunctionDispatcher dispatcher(&memory, &resolver);

  constexpr uint32_t kModA = 0x82000000u;
  constexpr uint32_t kCodeSize = 0x10000u;
  constexpr uint32_t kImageSize = 0x100000u;

  REQUIRE(dispatcher.InitializeFunctionTable(kModA, kCodeSize, kModA, kImageSize));

  constexpr uint32_t kModB = 0x83000000u;
  REQUIRE(dispatcher.InitializeFunctionTable(kModB, kCodeSize, kModB, kImageSize));

  uint32_t thunk_a = dispatcher.AllocateThunk(&DummyFn, kModA + 0x100);
  uint32_t thunk_b = dispatcher.AllocateThunk(&DummyFn, kModB + 0x100);

  CHECK(thunk_a >= kModA + kCodeSize);
  CHECK(thunk_a < kModA + kCodeSize + runtime::exec::FunctionDispatcher::kThunkReserveSize);
  CHECK(thunk_b >= kModB + kCodeSize);
  CHECK(thunk_b < kModB + kCodeSize + runtime::exec::FunctionDispatcher::kThunkReserveSize);

  CHECK(dispatcher.GetFunction(thunk_a) == &DummyFn);
  CHECK(dispatcher.GetFunction(thunk_b) == &DummyFn);
}

TEST_CASE("FunctionDispatcher: AllocateThunk(0) uses the entrypoint pool only when explicit",
          "[runtime][dispatcher]") {
  // caller_address=0 is reserved for host-initiated allocations that have no
  // guest caller (the entrypoint wiring its own __imp__* exports during
  // setup). It must land in the entrypoint module's pool.
  auto& memory = GetTestMemory();
  runtime::exec::ExportResolver resolver;
  runtime::exec::FunctionDispatcher dispatcher(&memory, &resolver);

  constexpr uint32_t kModA = 0x84000000u;
  constexpr uint32_t kCodeSize = 0x10000u;
  constexpr uint32_t kImageSize = 0x100000u;

  REQUIRE(dispatcher.InitializeFunctionTable(kModA, kCodeSize, kModA, kImageSize,
                                             /*table_base=*/0, /*is_entrypoint=*/true));

  uint32_t thunk = dispatcher.AllocateThunk(&DummyFn, 0);
  CHECK(thunk >= kModA + kCodeSize);
  CHECK(thunk < kModA + kCodeSize + runtime::exec::FunctionDispatcher::kThunkReserveSize);
}

TEST_CASE("FunctionDispatcher: AllocateThunk(0) rejects when no entrypoint registered",
          "[runtime][dispatcher]") {
  auto& memory = GetTestMemory();
  runtime::exec::ExportResolver resolver;
  runtime::exec::FunctionDispatcher dispatcher(&memory, &resolver);

  constexpr uint32_t kModA = 0x88000000u;
  constexpr uint32_t kCodeSize = 0x10000u;
  constexpr uint32_t kImageSize = 0x100000u;

  REQUIRE(dispatcher.InitializeFunctionTable(kModA, kCodeSize, kModA, kImageSize));

  CHECK(dispatcher.AllocateThunk(&DummyFn, 0) == 0);
}

TEST_CASE("FunctionDispatcher: AllocateThunk rejects caller_address outside any module",
          "[runtime][dispatcher]") {
  auto& memory = GetTestMemory();
  runtime::exec::ExportResolver resolver;
  runtime::exec::FunctionDispatcher dispatcher(&memory, &resolver);

  constexpr uint32_t kModA = 0x86000000u;
  constexpr uint32_t kCodeSize = 0x10000u;
  constexpr uint32_t kImageSize = 0x100000u;

  REQUIRE(dispatcher.InitializeFunctionTable(kModA, kCodeSize, kModA, kImageSize));

  // A non-zero caller_address that doesn't fall inside any module is a bug
  // in the caller: the right answer is to refuse, not to silently route the
  // thunk to the entrypoint pool.
  uint32_t thunk = dispatcher.AllocateThunk(&DummyFn, 0xDEADBEEFu);
  CHECK(thunk == 0);
}

TEST_CASE("FunctionDispatcher: SetFunction rejects image data below code_base",
          "[runtime][dispatcher]") {
  auto& memory = GetTestMemory();
  runtime::exec::ExportResolver resolver;
  runtime::exec::FunctionDispatcher dispatcher(&memory, &resolver);

  constexpr uint32_t kImageBase = 0x87000000u;
  constexpr uint32_t kCodeBase = kImageBase + 0x10000u;
  constexpr uint32_t kCodeSize = 0x10000u;
  constexpr uint32_t kImageSize = 0x100000u;

  REQUIRE(dispatcher.InitializeFunctionTable(kCodeBase, kCodeSize, kImageBase, kImageSize));
  CHECK_FALSE(dispatcher.SetFunction(kImageBase + 0x10, &DummyFn));
  CHECK(dispatcher.GetFunction(kImageBase + 0x10) == nullptr);
}

namespace {
constexpr uint32_t kRegisterModBase = 0x85000000u;
void RegisterOne(runtime::exec::IModuleRegistrar* registrar) {
  registrar->SetFunction(kRegisterModBase + 0x10, &DummyFn);
}
}  // namespace

TEST_CASE("FunctionDispatcher: UnregisterModule clears pool and slots", "[runtime][dispatcher]") {
  auto& memory = GetTestMemory();
  runtime::exec::ExportResolver resolver;
  runtime::exec::FunctionDispatcher dispatcher(&memory, &resolver);

  constexpr uint32_t kCodeSize = 0x10000u;
  constexpr uint32_t kImageSize = 0x100000u;

  REQUIRE(dispatcher.InitializeFunctionTable(kRegisterModBase, kCodeSize, kRegisterModBase,
                                             kImageSize));

  dispatcher.RegisterModule("modA", kRegisterModBase, &RegisterOne);

  uint32_t thunk = dispatcher.AllocateThunk(&DummyFn, kRegisterModBase + 0x100);
  REQUIRE(thunk != 0);
  REQUIRE(dispatcher.GetFunction(kRegisterModBase + 0x10) == &DummyFn);
  REQUIRE(dispatcher.GetFunction(thunk) == &DummyFn);

  auto cleared = dispatcher.UnregisterModule("modA");
  REQUIRE(cleared.has_value());
  CHECK(cleared->first == kRegisterModBase + kCodeSize);
  CHECK(cleared->second == thunk + 4);
  CHECK(dispatcher.GetFunction(kRegisterModBase + 0x10) == nullptr);
  CHECK(dispatcher.GetFunction(thunk) == nullptr);

  // Re-init must succeed: UnregisterModule destroys the per-module table so the
  // same code range can be reloaded without tripping the overlap check.
  REQUIRE(dispatcher.InitializeFunctionTable(kRegisterModBase, kCodeSize, kRegisterModBase,
                                             kImageSize));
  uint32_t thunk_after = dispatcher.AllocateThunk(&DummyFn, kRegisterModBase + 0x100);
  CHECK(thunk_after == thunk);
}

TEST_CASE("FunctionDispatcher: UnregisterModule on unknown id returns nullopt",
          "[runtime][dispatcher]") {
  auto& memory = GetTestMemory();
  runtime::exec::ExportResolver resolver;
  runtime::exec::FunctionDispatcher dispatcher(&memory, &resolver);
  CHECK_FALSE(dispatcher.UnregisterModule("nope").has_value());
}

// Les tests partagent une seule instance de Memory : chaque cas utilise des adresses distinctes.

TEST_CASE("FunctionDispatcher: relocated table receives the function slots",
          "[runtime][dispatcher]") {
  auto& memory = GetTestMemory();
  runtime::exec::ExportResolver resolver;
  runtime::exec::FunctionDispatcher dispatcher(&memory, &resolver);

  constexpr uint32_t kImageBase = 0x8A000000u;
  constexpr uint32_t kCodeSize = 0x10000u;
  constexpr uint32_t kImageSize = 0x100000u;
  constexpr uint32_t kTableBase = 0x8C000000u;

  REQUIRE(dispatcher.InitializeFunctionTable(kImageBase, kCodeSize, kImageBase, kImageSize,
                                             kTableBase));
  REQUIRE(dispatcher.SetFunction(kImageBase + 0x40, &DummyFn));

  // Slot de l'adresse invitée à table_base + (adresse - code_base) * 2.
  CHECK(*memory.TranslateVirtual<PPCFunc**>(kTableBase + 0x40 * 2) == &DummyFn);
  CHECK(dispatcher.GetFunction(kImageBase + 0x40) == &DummyFn);
}

TEST_CASE("FunctionDispatcher: table_base 0 keeps the default IMAGE_BASE + IMAGE_SIZE table",
          "[runtime][dispatcher]") {
  auto& memory = GetTestMemory();
  runtime::exec::ExportResolver resolver;
  runtime::exec::FunctionDispatcher dispatcher(&memory, &resolver);

  constexpr uint32_t kImageBase = 0x8F000000u;
  constexpr uint32_t kCodeSize = 0x10000u;
  constexpr uint32_t kImageSize = 0x100000u;

  REQUIRE(dispatcher.InitializeFunctionTable(kImageBase, kCodeSize, kImageBase, kImageSize));
  REQUIRE(dispatcher.SetFunction(kImageBase + 0x40, &DummyFn));
  CHECK(*memory.TranslateVirtual<PPCFunc**>(kImageBase + kImageSize + 0x40 * 2) == &DummyFn);
}

TEST_CASE("FunctionDispatcher: overlapping tables (direct, alias, outside heaps) are refused",
          "[runtime][dispatcher]") {
  if (!runtime::memory::XexHeapsAliased()) {
    SKIP("tas XEX séparés (défaut) : les recouvrements par alias n'existent qu'avec RT_ALIAS_XEX_HEAPS=1");
  }
  auto& memory = GetTestMemory();
  runtime::exec::ExportResolver resolver;
  runtime::exec::FunctionDispatcher dispatcher(&memory, &resolver);

  constexpr uint32_t kCodeSize = 0x10000u;
  constexpr uint32_t kImageSize = 0x100000u;

  // Module A : table en 0x8E000000, alias 0x9E000000 réservé dans le tas 0x9.
  constexpr uint32_t kImageA = 0x8D000000u;
  constexpr uint32_t kTableA = 0x8E000000u;
  REQUIRE(dispatcher.InitializeFunctionTable(kImageA, kCodeSize, kImageA, kImageSize, kTableA));

  // Module B : sa table tombe sur l'alias de la table de A (même mémoire physique).
  constexpr uint32_t kImageB = 0x8B000000u;
  CHECK_FALSE(dispatcher.InitializeFunctionTable(kImageB, kCodeSize, kImageB, kImageSize,
                                                 kTableA + 0x10000000u));

  // Module C : sa table chevauche directement celle de A.
  constexpr uint32_t kImageC = 0x8B800000u;
  CHECK_FALSE(dispatcher.InitializeFunctionTable(kImageC, kCodeSize, kImageC, kImageSize,
                                                 kTableA + 0x20000u));

  // Table hors des tas 0x8/0x9 : refusée par la mémoire.
  CHECK_FALSE(dispatcher.InitializeFunctionTable(kImageC, kCodeSize, kImageC, kImageSize,
                                                 0x40100000u));

  // Un refus ne laisse rien derrière : B et C s'enregistrent ensuite à l'emplacement par défaut
  // (B) et à une table libre (C).
  CHECK(dispatcher.InitializeFunctionTable(kImageB, kCodeSize, kImageB, kImageSize));
  CHECK(dispatcher.InitializeFunctionTable(kImageC, kCodeSize, kImageC, kImageSize,
                                           0x8BC00000u));
}

TEST_CASE("FunctionDispatcher: separate XEX heaps (default) have no alias overlap",
          "[runtime][dispatcher]") {
  if (runtime::memory::XexHeapsAliased()) {
    SKIP("RT_ALIAS_XEX_HEAPS=1 : tas XEX aliasés");
  }
  auto& memory = GetTestMemory();
  runtime::exec::ExportResolver resolver;
  runtime::exec::FunctionDispatcher dispatcher(&memory, &resolver);

  // Une image en 0x9xxxxxxx et une table en 0x8xxxxxxx de mêmes huit bits bas ne se recouvrent pas.
  CHECK_FALSE(runtime::memory::GuestRangesOverlap(0x917D0000u, 0x17000u, 0x817E0000u, 0x70000u));
  CHECK(runtime::memory::GuestRangesOverlap(0x817D0000u, 0x17000u, 0x817E0000u, 0x70000u));

  constexpr uint32_t kCodeSize = 0x10000u;
  constexpr uint32_t kImageSize = 0x100000u;
  constexpr uint32_t kImageA = 0x8D100000u;
  constexpr uint32_t kTableA = 0x8E100000u;
  REQUIRE(dispatcher.InitializeFunctionTable(kImageA, kCodeSize, kImageA, kImageSize, kTableA));
  // L'« alias » de la table de A est libre : une autre table y tient.
  constexpr uint32_t kImageB = 0x8B100000u;
  CHECK(dispatcher.InitializeFunctionTable(kImageB, kCodeSize, kImageB, kImageSize,
                                           kTableA + 0x10000000u));
  // Un recouvrement direct reste refusé.
  constexpr uint32_t kImageC = 0x8B900000u;
  CHECK_FALSE(dispatcher.InitializeFunctionTable(kImageC, kCodeSize, kImageC, kImageSize,
                                                 kTableA + 0x20000u));
}

TEST_CASE("FunctionDispatcher: table refused when its alias is already in use",
          "[runtime][dispatcher]") {
  if (!runtime::memory::XexHeapsAliased()) {
    SKIP("tas XEX séparés (défaut) : les recouvrements par alias n'existent qu'avec RT_ALIAS_XEX_HEAPS=1");
  }
  auto& memory = GetTestMemory();
  runtime::exec::ExportResolver resolver;
  runtime::exec::FunctionDispatcher dispatcher(&memory, &resolver);

  constexpr uint32_t kCodeSize = 0x10000u;
  constexpr uint32_t kImageSize = 0x100000u;
  constexpr uint32_t kImageBase = 0x8E800000u;
  constexpr uint32_t kTableBase = 0x8E900000u;
  constexpr uint32_t kBusyPage = 0x9E900000u + 0x2000u;  // dans l'alias de la table

  // Une page de l'alias est prise dans le tas 0x9 : la table doit être refusée et rien ne reste
  // enregistré.
  REQUIRE(memory.LookupHeap(kBusyPage)
              ->AllocFixed(kBusyPage, 0x1000, 0x1000,
                           runtime::memory::kMemoryAllocationReserve |
                               runtime::memory::kMemoryAllocationCommit,
                           runtime::memory::kMemoryProtectRead | runtime::memory::kMemoryProtectWrite));
  CHECK_FALSE(dispatcher.InitializeFunctionTable(kImageBase, kCodeSize, kImageBase, kImageSize,
                                                 kTableBase));

  memory.LookupHeap(kBusyPage)->Release(kBusyPage);
  CHECK(dispatcher.InitializeFunctionTable(kImageBase, kCodeSize, kImageBase, kImageSize,
                                           kTableBase));
}

namespace {

void ScribbleFn(PPCContext& ctx, uint8_t*) {
  ctx.r3.u64 = 0x1111;
  ctx.r14.u64 = 0xDEAD14;
  ctx.r31.u64 = 0;
  ctx.cr2.set_raw(0xF);
  ctx.ctr.u64 = 0xC7;
  ctx.xer.so = 1;
  ctx.msr = 0;
  ctx.f14.f64 = 1.0;
  ctx.v14.u32[0] = 0xAAAA;
}

}  // namespace

TEST_CASE("FunctionDispatcher: ExecuteTrap restores the interrupted register state",
          "[runtime][dispatcher]") {
  auto& memory = GetTestMemory();
  runtime::exec::ExportResolver resolver;
  runtime::exec::FunctionDispatcher dispatcher(&memory, &resolver);

  constexpr uint32_t kTrapModBase = 0x89000000u;
  constexpr uint32_t kCodeSize = 0x10000u;
  constexpr uint32_t kImageSize = 0x100000u;
  REQUIRE(dispatcher.InitializeFunctionTable(kTrapModBase, kCodeSize, kTrapModBase, kImageSize));

  constexpr uint32_t kAddr = kTrapModBase + 0x40;
  REQUIRE(dispatcher.SetFunction(kAddr, &ScribbleFn));

  // Execute writes its call record on the guest stack.
  constexpr uint32_t kStackPage = 0x89200000u;
  REQUIRE(memory.LookupHeap(kStackPage)
              ->AllocFixed(kStackPage, 0x10000, 0,
                           runtime::memory::kMemoryAllocationReserve | runtime::memory::kMemoryAllocationCommit,
                           runtime::memory::kMemoryProtectRead | runtime::memory::kMemoryProtectWrite));
  runtime::exec::ThreadState thread_state(1, kStackPage + 0x10000u, 0x60000000u, &memory);
  auto* ctx = thread_state.context();
  ctx->r14.u64 = 0x14141414;
  ctx->r31.u64 = 0x2E0B57D0;
  ctx->cr2.set_raw(0x2);
  ctx->ctr.u64 = 0xC0FFEE;
  ctx->xer.so = 0;
  ctx->f14.f64 = 2.5;
  ctx->v14.u32[0] = 0x5555;
  const uint32_t saved_msr = ctx->msr;
  const uint64_t saved_r1 = ctx->r1.u64;

  uint64_t args[] = {0};
  dispatcher.ExecuteTrap(&thread_state, kAddr, args, runtime::countof(args));

  CHECK(ctx->r14.u64 == 0x14141414);
  CHECK(ctx->r31.u64 == 0x2E0B57D0);
  CHECK(ctx->cr2.raw() == 0x2);
  CHECK(ctx->ctr.u64 == 0xC0FFEE);
  CHECK(ctx->xer.so == 0);
  CHECK(ctx->msr == saved_msr);
  CHECK(ctx->f14.f64 == 2.5);
  CHECK(ctx->v14.u32[0] == 0x5555);
  CHECK(ctx->r1.u64 == saved_r1);
}

TEST_CASE("PPCContext: non-volatile save area round-trips cr2-cr4 and fpscr",
          "[runtime][context]") {
  PPCContext ctx{};
  ctx.r31.u64 = 0x31313131;
  ctx.cr2.set_raw(0x5);
  ctx.cr3.set_raw(0xA);
  ctx.cr4.set_raw(0x3);
  ctx.f14.f64 = 4.25;
  ctx.v64.u32[0] = 0x64646464;
  ctx.fpscr.csr = ctx.fpscr.getcsr();
  const uint32_t saved_csr = ctx.fpscr.csr;

  uint8_t area[PPCContext::kNonVolatileSaveSize];
  ctx.SaveNonVolatiles(area);

  ctx.r31.u64 = 0;
  ctx.cr2.set_raw(0);
  ctx.cr3.set_raw(0);
  ctx.cr4.set_raw(0);
  ctx.f14.f64 = 0.0;
  ctx.v64.u32[0] = 0;
  ctx.fpscr.csr = 0;

  ctx.RestoreNonVolatiles(area);

  CHECK(ctx.r31.u64 == 0x31313131);
  CHECK(ctx.cr2.raw() == 0x5);
  CHECK(ctx.cr3.raw() == 0xA);
  CHECK(ctx.cr4.raw() == 0x3);
  CHECK(ctx.f14.f64 == 4.25);
  CHECK(ctx.v64.u32[0] == 0x64646464);
  CHECK(ctx.fpscr.csr == saved_csr);
  CHECK(ctx.fpscr.getcsr() == saved_csr);
}

TEST_CASE("PPCContext: restoring a zeroed fpscr leaves host FP exception masks intact",
          "[runtime][context]") {
  PPCContext ctx{};
  const uint32_t host_before = ctx.fpscr.getcsr();

  uint8_t area[PPCContext::kNonVolatileSaveSize] = {};
  ctx.RestoreNonVolatiles(area);

  constexpr uint32_t kGuestMask = PPCFPSCRRegister::GuestMask;
  CHECK((ctx.fpscr.getcsr() & ~kGuestMask) == (host_before & ~kGuestMask));
  CHECK(ctx.fpscr.csr == ctx.fpscr.getcsr());
}

namespace {

void DpcMarkFn(PPCContext& ctx, uint8_t*) {
  ctx.r3.u64 = ctx.r3.u64 + ctx.r4.u64;
}

}  // namespace

// DPC body outside the global critical region (xam_recompile.md « Network »): a thread holding the
// region (guest mtmsrd section, blocked on a spin lock the DPC wants) must not stop a DPC.
TEST_CASE("FunctionDispatcher: ExecuteDpc runs while another thread holds the global region",
          "[runtime][dispatcher]") {
  auto& memory = GetTestMemory();
  runtime::exec::ExportResolver resolver;
  runtime::exec::FunctionDispatcher dispatcher(&memory, &resolver);

  constexpr uint32_t kModBase = 0x8A000000u;
  constexpr uint32_t kCodeSize = 0x10000u;
  constexpr uint32_t kImageSize = 0x100000u;
  REQUIRE(dispatcher.InitializeFunctionTable(kModBase, kCodeSize, kModBase, kImageSize));
  constexpr uint32_t kAddr = kModBase + 0x40;
  REQUIRE(dispatcher.SetFunction(kAddr, &DpcMarkFn));

  constexpr uint32_t kPcr = 0x60000000u;
  memory.LookupHeap(kPcr)->AllocFixed(kPcr, 0x1000, 0x1000,
                                      runtime::memory::kMemoryAllocationReserve |
                                          runtime::memory::kMemoryAllocationCommit,
                                      runtime::memory::kMemoryProtectRead |
                                          runtime::memory::kMemoryProtectWrite);
  runtime::memory::store_and_swap<uint32_t>(memory.TranslateVirtual(kPcr), 0xABCD1234u);

  auto run = [&](bool dpc, uint32_t* tls_after, uint64_t* result) {
    runtime::exec::ThreadState thread_state(2, 0x70000000u, kPcr, &memory);
    uint64_t args[] = {40, 2};
    *result = dpc ? dispatcher.ExecuteDpc(&thread_state, kAddr, args, runtime::countof(args))
                  : dispatcher.ExecuteInterrupt(&thread_state, kAddr, args, runtime::countof(args));
    *tls_after = runtime::memory::load_and_swap<uint32_t>(memory.TranslateVirtual(kPcr));
  };

  std::unique_lock<std::recursive_mutex> held(runtime::thread::global_critical_region::mutex());

  uint32_t tls = 0, isr_tls = 0;
  uint64_t result = 0, isr_result = 0;
  std::atomic<bool> dpc_done{false}, isr_done{false};
  std::thread dpc_thread([&] {
    run(true, &tls, &result);
    dpc_done = true;
  });
  std::thread isr_thread([&] {
    run(false, &isr_tls, &isr_result);
    isr_done = true;
  });

  // The DPC completes while the region is held elsewhere; the ISR stays blocked on it.
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
  while (!dpc_done && std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  std::this_thread::sleep_for(std::chrono::milliseconds(50));
  const bool dpc_finished = dpc_done.load();
  const bool isr_blocked = !isr_done.load();
  held.unlock();
  dpc_thread.join();
  isr_thread.join();

  CHECK(dpc_finished);
  CHECK(isr_blocked);
  CHECK(result == 42);
  CHECK(tls == 0xABCD1234u);  // TLS pointer restored after the DPC
  CHECK(isr_result == 42);
  CHECK(isr_tls == 0xABCD1234u);
}
