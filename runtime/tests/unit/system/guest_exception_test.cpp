/**
 * @file        tests/unit/system/guest_exception_test.cpp
 * @brief       Exceptions de l'invité : relecture de prologues, `__except`, `__finally`, `_local_unwind`, `catch`, STOP
 *
 * Les fonctions « recompilées » sont écrites à la main sur le modèle du générateur ; leur prologue existe aussi en code PowerPC dans
 * l'image invitée, comme leur `.pdata` et leur table de portées, seuls lus par le parcours.
 */

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers.hpp>

#include <fmt/format.h>

#include <array>
#include <cstring>
#include <functional>
#include <map>
#include <stdexcept>
#include <string>
#include <vector>

#include <runtime/memory/utils.h>
#include <runtime/ppc/context.h>
#include <runtime/ppc/guest_unwind.h>
#include <runtime/system/export_resolver.h>
#include <runtime/system/function_dispatcher.h>
#include <runtime/system/guest_exception.h>
#include <runtime/system/thread_state.h>
#include <runtime/system/xmemory.h>

#include "test_memory.h"

namespace {

using runtime::exec::FunctionDispatcher;
using runtime::exec::ThreadState;
using runtime::system::GuestCallRecord;
using runtime::system::GuestExceptions;
using runtime::system::GuestFrame;

constexpr uint32_t kImage = 0x86000000, kCode = kImage + 0x1000, kPdata = kImage + 0x8000, kTables = kImage + 0x9000;
constexpr uint32_t kStack = 0x86200000, kStackSize = 0x40000, kTable = 0x86300000;
constexpr uint32_t kHandler = kCode + 0x6F00;  // __C_specific_handler

struct Stopped : std::runtime_error {
  using std::runtime_error::runtime_error;
};

std::vector<std::string> trace;
std::map<uint32_t, std::function<void(PPCContext&)>> bodies;

// La table de fonctions d'un module n'est jamais rendue par Memory : image, pile et répartiteur servent à tous les cas.
FunctionDispatcher& SharedDispatcher() {
  static runtime::exec::ExportResolver resolver;
  static FunctionDispatcher dispatcher(&runtime::testing::GetTestMemory(), &resolver);
  static const bool ready = [] {
    auto* heap = runtime::testing::GetTestMemory().LookupHeap(kImage);
    constexpr uint32_t kAlloc = runtime::memory::kMemoryAllocationReserve | runtime::memory::kMemoryAllocationCommit;
    constexpr uint32_t kRw = runtime::memory::kMemoryProtectRead | runtime::memory::kMemoryProtectWrite;
    return heap->AllocFixed(kImage, 0x10000, 0, kAlloc, kRw) && heap->AllocFixed(kStack, kStackSize, 0, kAlloc, kRw) &&
           dispatcher.InitializeFunctionTable(kCode, 0x7000, kImage, 0x10000, kTable);
  }();
  REQUIRE(ready);
  return dispatcher;
}

struct World {
  runtime::memory::Memory& memory = runtime::testing::GetTestMemory();
  FunctionDispatcher& dispatcher = SharedDispatcher();
  GuestExceptions eh{&memory, &dispatcher};
  std::map<uint32_t, uint32_t> pdata;  // début → second mot

  static World* current;

  void W(uint32_t address, uint32_t value) { runtime::memory::store_and_swap<uint32_t>(memory.TranslateVirtual(address), value); }
  void W64(uint32_t address, uint64_t value) { runtime::memory::store_and_swap<uint64_t>(memory.TranslateVirtual(address), value); }
  uint32_t R(uint32_t address) { return runtime::memory::load_and_swap<uint32_t>(memory.TranslateVirtual(address)); }
  uint64_t R64(uint32_t address) { return runtime::memory::load_and_swap<uint64_t>(memory.TranslateVirtual(address)); }
  void Le(uint32_t address, uint32_t value) { W(address, __builtin_bswap32(value)); }

  World() {
    std::memset(memory.TranslateVirtual(kImage), 0, 0x10000);
    std::memset(memory.TranslateVirtual(kStack), 0, kStackSize);
    W(kImage, 0x4D5A0000);
    Le(kImage + 0x3C, 0x80);
    W(kImage + 0x80, 0x50450000);
    Le(kImage + 0x80 + 0x18 + 0x60 + 24, kPdata - kImage);
    dispatcher.SetFunction(kHandler, [](PPCContext& ctx, uint8_t*) {
      ctx.r3.u64 = current->eh.CSpecificHandler(ctx, ctx.r3.u32, ctx.r4.u32, ctx.r5.u32, ctx.r6.u32);
    });
    trace.clear();
    bodies.clear();
    current = this;
    GuestExceptions::stop_hook = [](const char* reason) { throw Stopped(reason); };
  }
  ~World() { GuestExceptions::stop_hook = nullptr; }

  // Fonction : prologue en code invité, `.pdata`, table de portées {début, fin, filtre ou finally, except} ; corps hôte.
  void Define(uint32_t address, std::vector<uint32_t> prolog, std::function<void(PPCContext&)> body,
              std::vector<std::array<uint32_t, 4>> scopes = {}, uint32_t handler = kHandler) {
    for (size_t i = 0; i < prolog.size(); ++i) W(address + 4 * uint32_t(i), prolog[i]);
    pdata[address] = uint32_t(prolog.size()) | (0x100 / 4) << 8 | 1u << 30 | (scopes.empty() ? 0 : 1u << 31);
    if (!scopes.empty()) {
      const uint32_t table = kTables + (address - kCode) / 2;
      W(address - 8, handler);
      W(address - 4, table);
      W(table, uint32_t(scopes.size()));
      for (size_t i = 0; i < scopes.size(); ++i)
        for (size_t j = 0; j < 4; ++j) W(table + 4 + 16 * uint32_t(i) + 4 * uint32_t(j), scopes[i][j]);
    }
    uint32_t at = kPdata;
    for (const auto& [begin, data] : pdata) {
      W(at, begin);
      W(at + 4, data);
      at += 8;
    }
    Le(kImage + 0x80 + 0x18 + 0x60 + 28, at - kPdata);
    bodies[address] = std::move(body);
  }

  void Bl(PPCContext& ctx, uint32_t from, uint32_t to) {
    ctx.lr = from + 4;
    bodies.at(to)(ctx);
  }
  void Raise(PPCContext& ctx, uint32_t from, uint32_t code, uint32_t flags = 0) {
    const uint32_t record = ctx.r1.u32 + 0x50;
    std::memset(memory.TranslateVirtual(record), 0, 0x50);
    W(record, code);
    W(record + 4, flags);
    ctx.lr = from + 4;
    eh.RaiseException(ctx, record);
  }
};
World* World::current = nullptr;

// Prologue usuel et son effet : mflr r12 ; stw r12,-8(r1) ; std r31,-16(r1) ; stwu r1,-256(r1).
const std::vector<uint32_t> kProlog = {0x7D8802A6, 0x9181FFF8, 0xFBE1FFF0, 0x9421FF00};
void Enter(PPCContext& ctx) {
  auto& w = *World::current;
  const uint32_t sp = ctx.r1.u32;
  w.W(sp - 8, uint32_t(ctx.lr));
  w.W64(sp - 16, ctx.r31.u64);
  w.W(sp - 256, sp);
  ctx.r1.u64 = sp - 256;
}
void Leave(PPCContext& ctx) {
  auto& w = *World::current;
  const uint32_t sp = ctx.r1.u32 + 256;
  ctx.lr = w.R(sp - 8);
  ctx.r31.u64 = w.R64(sp - 16);
  ctx.r1.u64 = sp;
}

// Forme émise par le générateur pour une fonction à points de reprise.
void Owner(PPCContext& ctx, std::vector<uint32_t> points, const std::function<void(uint32_t)>& body) {
  const uint32_t entry_sp = ctx.r1.u32;
  uint32_t resume = 0;
  for (;;) try {
      body(resume);
      return;
    } catch (const runtime::ppc::GuestUnwind& u) {
      if (!u.Targets(entry_sp, points.data(), points.size())) throw;
      u.Restore(ctx);
      resume = u.ip;
    }
}

// Filtre : code de l'exception accepté ou refusé ; r12 = cadre du propriétaire.
std::function<void(PPCContext&)> Filter(const std::string& name, int32_t verdict) {
  return [=](PPCContext& ctx) {
    auto& w = *World::current;
    trace.push_back(fmt::format("{}:{:X}", name, w.R(w.R(ctx.r3.u32))));
    ctx.r3.s64 = verdict;
  };
}
std::function<void(PPCContext&)> Finally(const std::string& name) {
  return [=](PPCContext& ctx) { trace.push_back(fmt::format("{}:{}", name, ctx.r3.u32)); };
}

template <uint32_t Address>
void Thunk(PPCContext& ctx, uint8_t*) {
  bodies.at(Address)(ctx);
}
#define GUEST(w, address) (w).dispatcher.SetFunction(address, &Thunk<address>)

constexpr uint32_t kOuter = kCode + 0x100, kMiddle = kCode + 0x300, kLeaf = kCode + 0x500, kFilterA = kCode + 0x700,
                   kFilterB = kCode + 0x900, kFinallyA = kCode + 0xB00, kFinallyB = kCode + 0xD00;

struct Thread {
  ThreadState state;
  PPCContext& ctx;
  explicit Thread(World& w) : state(1, kStack + kStackSize - 0x100, kStack, &w.memory), ctx(*state.context()) {}
  void Run(World& w) {
    w.dispatcher.Execute(&state, kOuter, nullptr, 0);
  }
};

std::string Joined() {
  std::string out;
  for (const auto& t : trace) out += (out.empty() ? "" : " ") + t;
  return out;
}

}  // namespace

TEST_CASE("Guest unwind reads every prologue form", "[runtime][exception]") {
  World w;
  PPCContext ctx{};
  const uint32_t entry = kStack + 0x8000;
  GuestFrame frame;

  SECTION("save helper, FPR, VMX, CR, large frame") {
    // __savegprlr_30 : std r30,-24(r1) ; std r31,-16(r1) ; stw r12,-8(r1) ; blr
    const uint32_t helper = kCode + 0x2000;
    uint32_t at = helper;
    for (const uint32_t word : {0xFBC1FFE8u, 0xFBE1FFF0u, 0x9181FFF8u, 0x4E800020u}) {
      w.W(at, word);
      at += 4;
    }
    const uint32_t f = kCode + 0x1000;
    w.Define(f,
             {
                 0x7D8802A6,                                  // mflr r12
                 0x48000001 | ((helper - (f + 4)) & 0x3FFFFFC),  // bl __savegprlr_30
                 0x7D800026,                                  // mfcr r12
                 0x9181FFFC,                                  // stw r12,-4(r1)
                 0xDBE1FFE0,                                  // stfd f31,-32(r1)
                 0x3960FFC0,                                  // li r11,-64
                 0x7FEB09CE,                                  // stvx v31,r11,r1
                 0x3960FFB0,                                  // li r11,-80
                 0x100B09CB,                                  // stvx128 v64,r11,r1
                 0x3D80FFFF,                                  // lis r12,-1
                 0x7C21616E,                                  // stwux r1,r1,r12
             },
             {});
    w.W64(entry - 24, 0x3030303030303030);
    w.W64(entry - 16, 0x3131313131313131);
    w.W(entry - 8, 0x12345678);
    w.W(entry - 4, 0x00ABC000);
    w.W64(entry - 32, 0x4004000000000000);
    for (uint32_t i = 0; i < 4; ++i) {
      w.W(entry - 64 + 4 * i, 0x31000000 + i);
      w.W(entry - 80 + 4 * i, 0x64000000 + i);
    }
    // Trame de 64 Kio : hors de la zone de test, ramenée à 4 Kio par une chaîne arrière écrite à la main.
    ctx.r1.u64 = entry - 0x1000;
    w.W(ctx.r1.u32, entry);
    REQUIRE(w.eh.VirtualUnwind(f + 0x80, ctx, frame));
    CHECK(frame.establisher == entry);
    CHECK(frame.return_address == 0x12345678);
    CHECK(frame.caller.r1.u32 == entry);
    CHECK(frame.caller.r30.u64 == 0x3030303030303030);
    CHECK(frame.caller.r31.u64 == 0x3131313131313131);
    CHECK(frame.caller.f31.f64 == 2.5);
    CHECK(frame.caller.v31.u32[3] == 0x31000000);
    CHECK(frame.caller.v31.u32[0] == 0x31000003);
    CHECK(frame.caller.v64.u32[3] == 0x64000000);
    CHECK(frame.caller.cr2.raw() == 0xA);
    CHECK(frame.caller.cr3.raw() == 0xB);
    CHECK(frame.caller.cr4.raw() == 0xC);

    // Au milieu du prologue, avant stwux : r1 est encore celui de l'entrée, les registres déjà rangés sont relus.
    ctx.r1.u64 = entry;
    REQUIRE(w.eh.VirtualUnwind(f + 8, ctx, frame));
    CHECK(frame.establisher == entry);
    CHECK(frame.return_address == 0x12345678);
    CHECK(frame.caller.r30.u64 == 0x3030303030303030);
  }

  SECTION("lr kept in a register (_UnwindNestedFrames)") {
    const uint32_t f = kCode + 0x1000;
    w.Define(f, {0xFBE1FFF8, 0x7FE802A6, 0x9421FF00}, {});  // std r31,-8(r1) ; mflr r31 ; stwu r1,-256(r1)
    w.W64(entry - 8, 0x77);
    ctx.r1.u64 = entry - 256;
    w.W(ctx.r1.u32, entry);
    ctx.r31.u64 = 0x86001234;
    REQUIRE(w.eh.VirtualUnwind(f + 0x40, ctx, frame));
    CHECK(frame.return_address == 0x86001234);
    CHECK(frame.caller.r31.u64 == 0x77);
  }

  SECTION("leaf, then broken back chain") {
    ctx.r1.u64 = entry;
    ctx.lr = 0x86004321;
    REQUIRE(w.eh.VirtualUnwind(kCode + 0x3000, ctx, frame));
    CHECK_FALSE(frame.function);
    CHECK(frame.return_address == 0x86004321);

    const uint32_t f = kCode + 0x1000;
    w.Define(f, kProlog, {});
    w.W(entry, entry - 0x100);
    CHECK_FALSE(w.eh.VirtualUnwind(f + 0x40, ctx, frame));
  }
}

TEST_CASE("CONTEXT round-trips every guest register", "[runtime][exception]") {
  World w;
  PPCContext a{}, b{};
  uint64_t seed = 1;
  auto* gpr = &a.r3;
  for (uint32_t i = 0; i < 32; ++i) gpr[i].u64 = seed++ * 0x0101010101010101;
  for (uint32_t i = 0; i < 32; ++i) (&a.f0)[i].u64 = seed++ * 0x0101010101010101;
  for (uint32_t i = 0; i < 128; ++i)
    for (uint32_t j = 0; j < 16; ++j) (&a.v0)[i].u8[j] = uint8_t(i * 7 + j);
  for (uint32_t i = 0; i < 8; ++i) (&a.cr0)[i].set_raw(i + 1);
  a.lr = 0x82001234;
  a.ctr.u64 = 0x55;
  a.xer = {1, 0, 1};
  const uint32_t at = kStack + 0x100;
  w.eh.StoreContext(at, a, 0x82005678);
  CHECK(w.R(at + 8) == 0x82005678);
  CHECK(w.R64(at + 0x18 + 8) == a.r1.u64);
  CHECK(w.R64(at + 0x18 + 24) == a.r3.u64);
  CHECK(w.R(at + 0x118) == 0x12345678);
  CHECK(w.eh.LoadContext(at, b) == 0x82005678);
  CHECK(std::memcmp(&a.r3, &b.r3, 32 * 8) == 0);
  CHECK(std::memcmp(&a.f0, &b.f0, 32 * 8) == 0);
  CHECK(std::memcmp(&a.v0, &b.v0, 128 * 16) == 0);
  CHECK(b.cr7.raw() == 8);
  CHECK(b.lr == 0x82001234);
  CHECK(b.xer.ca == 1);
}

TEST_CASE("SEH: filters first, then __finally, then __except in the owner", "[runtime][exception]") {
  World w;
  const uint32_t resume = kOuter + 0x80;
  int32_t inner_verdict = 0;
  uint32_t seen_code = 0, seen_r31 = 0;

  // extérieur : __try { milieu } __except(A)
  w.Define(kOuter, kProlog, [&](PPCContext& ctx) {
    Owner(ctx, {resume}, [&](uint32_t ip) {
      if (!ip) {
        Enter(ctx);
        ctx.r31.u64 = 0x5151;
        w.Bl(ctx, kOuter + 0x20, kMiddle);
        trace.push_back("not reached");
      } else {
        seen_code = ctx.r3.u32;
        seen_r31 = ctx.r31.u32;
        trace.push_back("except A");
      }
      Leave(ctx);
    });
  }, {{kOuter + 0x10, kOuter + 0x24, kFilterA, resume}});
  // milieu : __try { __try { feuille } __finally(A) } __except(B)
  w.Define(kMiddle, kProlog, [&](PPCContext& ctx) {
    Owner(ctx, {kMiddle + 0x80}, [&](uint32_t ip) {
      if (!ip) {
        Enter(ctx);
        ctx.r31.u64 = 0x6161;
        w.Bl(ctx, kMiddle + 0x20, kLeaf);
        trace.push_back("not reached");
      } else {
        trace.push_back("except B");
      }
      Leave(ctx);
    });
  }, {{kMiddle + 0x10, kMiddle + 0x24, kFinallyA, 0}, {kMiddle + 0x08, kMiddle + 0x30, kFilterB, kMiddle + 0x80}});
  w.Define(kLeaf, kProlog, [&](PPCContext& ctx) {
    Enter(ctx);
    ctx.r31.u64 = 0x7171;
    w.Raise(ctx, kLeaf + 0x20, 0xC0000094);
    trace.push_back("continued");
    Leave(ctx);
  });
  w.Define(kFilterA, {}, Filter("filter A", 1));
  w.Define(kFilterB, {}, [&](PPCContext& ctx) { Filter("filter B", inner_verdict)(ctx); });
  w.Define(kFinallyA, {}, Finally("finally A"));
  GUEST(w, kOuter); GUEST(w, kFilterA); GUEST(w, kFilterB); GUEST(w, kFinallyA);

  Thread t(w);
  t.ctx.r31.u64 = 0x4141;
  const uint64_t r1 = t.ctx.r1.u64;

  SECTION("refused inside, taken outside") {
    t.Run(w);
    CHECK(Joined() == "filter B:C0000094 filter A:C0000094 finally A:1 except A");
    CHECK(seen_code == 0xC0000094);
    CHECK(seen_r31 == 0x5151);
  }
  SECTION("taken by the inner function") {
    inner_verdict = 1;
    t.Run(w);
    CHECK(Joined() == "filter B:C0000094 finally A:1 except B not reached");
  }
  SECTION("continue execution") {
    inner_verdict = -1;
    t.Run(w);
    CHECK(Joined() == "filter B:C0000094 continued not reached not reached");
  }
  CHECK(t.ctx.r1.u64 == r1);
  CHECK(t.ctx.r31.u64 == 0x4141);
}

TEST_CASE("SEH: recursion resumes in the frame whose filter accepted", "[runtime][exception]") {
  World w;
  int calls = 0, depth = 0, resumed_at = -1;
  w.Define(kOuter, kProlog, [&](PPCContext& ctx) {
    const int level = depth++;
    Owner(ctx, {kOuter + 0x80}, [&](uint32_t ip) {
      if (!ip) {
        Enter(ctx);
        if (level < 3) w.Bl(ctx, kOuter + 0x20, kOuter);
        else w.Raise(ctx, kOuter + 0x20, 0xE0000001);
      } else {
        resumed_at = level;
      }
      Leave(ctx);
    });
  }, {{kOuter + 0x10, kOuter + 0x24, kFilterA, kOuter + 0x80}});
  w.Define(kFilterA, {}, [&](PPCContext& ctx) { ctx.r3.u64 = ++calls == 3; });  // niveaux 3 et 2 refusent, 1 accepte
  GUEST(w, kOuter); GUEST(w, kFilterA);
  Thread t(w);
  const uint64_t r1 = t.ctx.r1.u64;
  t.Run(w);
  CHECK(calls == 3);
  CHECK(resumed_at == 1);
  CHECK(t.ctx.r1.u64 == r1);
}

TEST_CASE("_local_unwind runs __finally once and leaves the outer scopes open", "[runtime][exception]") {
  World w;
  // __try { __try { return; } __finally(A) } __finally(B) : la cible est dans la portée de B seulement.
  const uint32_t target = kOuter + 0x50;
  w.Define(kOuter, kProlog, [&](PPCContext& ctx) {
    const uint32_t establisher = ctx.r1.u32;
    Owner(ctx, {target}, [&](uint32_t ip) {
      if (!ip) {
        Enter(ctx);
        ctx.r3.u64 = establisher;
        ctx.r4.u64 = target;
        w.Bl(ctx, kOuter + 0x20, kMiddle);
        trace.push_back("not reached");
      } else {
        trace.push_back("resumed");
      }
      Leave(ctx);
    });
  }, {{kOuter + 0x10, kOuter + 0x30, kFinallyA, 0}, {kOuter + 0x08, kOuter + 0x60, kFinallyB, 0}});
  w.Define(kMiddle, kProlog, [&](PPCContext& ctx) {
    Enter(ctx);
    ctx.lr = kMiddle + 0x24;
    w.eh.Unwind(ctx, ctx.r3.u32, ctx.r4.u32, 0, 0);
    trace.push_back("returned");
    Leave(ctx);
  });
  w.Define(kFinallyA, {}, Finally("finally A"));
  w.Define(kFinallyB, {}, Finally("finally B"));
  GUEST(w, kOuter); GUEST(w, kFinallyA); GUEST(w, kFinallyB);
  Thread t(w);
  t.Run(w);
  CHECK(Joined() == "finally A:1 resumed");
}

TEST_CASE("An exception crosses host callbacks and restores the bound thread", "[runtime][exception]") {
  World w;
  Thread t(w);
  ThreadState other(2, kStack + 0x10000, kStack, &w.memory);
  ThreadState* bound = nullptr;
  bool destroyed = false;
  w.Define(kOuter, kProlog, [&](PPCContext& ctx) {
    Owner(ctx, {kOuter + 0x80}, [&](uint32_t ip) {
      if (!ip) {
        Enter(ctx);
        ctx.lr = kOuter + 0x24;  // export du noyau qui rappelle l'invité
        struct Raii {
          bool& flag;
          ~Raii() { flag = true; }
        } raii{destroyed};
        w.dispatcher.Execute(&t.state, kLeaf, nullptr, 0);
        trace.push_back("not reached");
      } else {
        bound = ThreadState::Get();
        trace.push_back("except");
      }
      Leave(ctx);
    });
  }, {{kOuter + 0x10, kOuter + 0x24, kFilterA, kOuter + 0x80}});
  w.Define(kLeaf, kProlog, [&](PPCContext& ctx) {
    Enter(ctx);
    w.Raise(ctx, kLeaf + 0x20, 0xE0000002);
    trace.push_back("not reached");
  });
  w.Define(kFilterA, {}, Filter("filter", 1));
  GUEST(w, kOuter); GUEST(w, kLeaf); GUEST(w, kFilterA);
  ThreadState::Bind(&other);
  t.Run(w);
  CHECK(Joined() == "filter:E0000002 except");
  CHECK(destroyed);
  CHECK(bound == &t.state);
  CHECK(ThreadState::Get() == &other);
  ThreadState::Bind(nullptr);
}

TEST_CASE("An exception raised by __finally replaces the first and does not run it again", "[runtime][exception]") {
  World w;
  w.Define(kOuter, kProlog, [&](PPCContext& ctx) {
    Owner(ctx, {kOuter + 0x80}, [&](uint32_t ip) {
      if (!ip) {
        Enter(ctx);
        w.Bl(ctx, kOuter + 0x20, kMiddle);
      } else {
        trace.push_back(fmt::format("except:{:X}", ctx.r3.u32));
      }
      Leave(ctx);
    });
  }, {{kOuter + 0x10, kOuter + 0x24, kFilterA, kOuter + 0x80}});
  w.Define(kMiddle, kProlog, [&](PPCContext& ctx) {
    Enter(ctx);
    w.Bl(ctx, kMiddle + 0x20, kLeaf);
  }, {{kMiddle + 0x10, kMiddle + 0x24, kFinallyA, 0}, {kMiddle + 0x08, kMiddle + 0x30, kFinallyB, 0}});
  w.Define(kLeaf, kProlog, [&](PPCContext& ctx) {
    Enter(ctx);
    w.Raise(ctx, kLeaf + 0x20, 0xE0000001);
  }, {{kLeaf + 0x10, kLeaf + 0x24, kCode + 0xF00, 0}});
  w.Define(kFinallyA, kProlog, [&](PPCContext& ctx) {
    Enter(ctx);
    trace.push_back("finally A");
    w.Raise(ctx, kFinallyA + 0x20, 0xE0000002);
  });
  w.Define(kFinallyB, {}, Finally("finally B"));
  w.Define(kCode + 0xF00, {}, Finally("finally leaf"));
  w.Define(kFilterA, {}, Filter("filter", 1));
  GUEST(w, kOuter); GUEST(w, kFinallyA); GUEST(w, kFinallyB); GUEST(w, kFilterA); GUEST(w, kCode + 0xF00);
  Thread t(w);
  t.Run(w);
  CHECK(Joined() == "filter:E0000001 finally leaf:1 finally A filter:E0000002 finally B:1 except:E0000002");
}

TEST_CASE("C++ catch: RtlUnwind returns to _UnwindNestedFrames, then _JumpToContinuation resumes", "[runtime][exception]") {
  World w;
  constexpr uint32_t kCxxHandler = kCode + 0x1100, kNested = kCode + 0x1300, kCatch = kCode + 0x1500;
  const uint32_t resume = kOuter + 0x80, saved = kStack + 0x100;
  bool rethrow = false;
  w.Define(kOuter, kProlog, [&](PPCContext& ctx) {
    Owner(ctx, {resume}, [&](uint32_t ip) {
      if (!ip) {
        Enter(ctx);
        ctx.r31.u64 = 0x5151;
        w.Bl(ctx, kOuter + 0x20, kLeaf);
      } else {
        trace.push_back(fmt::format("after catch:{:X}", ctx.r31.u32));
      }
      Leave(ctx);
    });
  }, {{0, 0, 0, 0}}, kCxxHandler);
  w.Define(kLeaf, kProlog, [&](PPCContext& ctx) {
    Enter(ctx);
    w.Raise(ctx, kLeaf + 0x20, 0xE06D7363, 1);
  }, {{kLeaf + 0x10, kLeaf + 0x24, kFinallyA, 0}});
  // Modèle de __CxxFrameHandler + CatchIt (KA 831A7BC0, 831A7648).
  w.Define(kCxxHandler, kProlog, [&](PPCContext& ctx) {
    const uint32_t record = ctx.r3.u32, establisher = ctx.r4.u32, context = ctx.r5.u32;
    Enter(ctx);
    if (w.R(record + 4) & 0x66) {
      if (w.R(record + 4) & 0x20) {
        trace.push_back("target");
        std::memcpy(w.memory.TranslateVirtual(saved), w.memory.TranslateVirtual(context), 0xA40);
        std::memcpy(w.memory.TranslateVirtual(context), w.memory.TranslateVirtual(saved + 0x1000), 0xA40);
      }
      ctx.r3.u64 = 1;
      Leave(ctx);
      ctx.r3.u64 = 1;
      return;
    }
    trace.push_back("search");
    if (rethrow && w.R(record) != 0xE06D7363) {
      Leave(ctx);
      ctx.r3.u64 = 1;
      return;
    }
    ctx.r3.u64 = establisher;
    ctx.r5.u64 = record;
    w.Bl(ctx, kCxxHandler + 0x20, kNested);
    trace.push_back("catch");
    w.Bl(ctx, kCxxHandler + 0x40, kCatch);
    // _JumpToContinuation
    w.eh.LoadContext(saved, ctx);
    ctx.lr = resume;
    rt_guest_resume(ctx, w.memory.virtual_membase());
  });
  w.Define(kNested, {0xFBE1FFF0, 0x7FE802A6, 0x9421FF00}, [&](PPCContext& ctx) {
    const uint32_t sp = ctx.r1.u32;
    w.W64(sp - 16, ctx.r31.u64);
    ctx.r31.u64 = ctx.lr;
    w.W(sp - 256, sp);
    ctx.r1.u64 = sp - 256;
    w.eh.StoreContext(saved + 0x1000, ctx, kNested + 0x24);
    ctx.lr = kNested + 0x24;
    w.eh.Unwind(ctx, ctx.r3.u32, kNested + 0x24, ctx.r5.u32, 0);
    trace.push_back("nested returned");
    CHECK(ctx.r1.u32 == sp - 256);
    ctx.lr = ctx.r31.u64;
    ctx.r31.u64 = w.R64(sp - 16);
    ctx.r1.u64 = sp;
  });
  w.Define(kCatch, kProlog, [&](PPCContext& ctx) {
    Enter(ctx);
    if (rethrow) w.Raise(ctx, kCatch + 0x20, 0xE0000009);
    Leave(ctx);
  });
  w.Define(kFinallyA, {}, Finally("cleanup"));
  GUEST(w, kOuter); GUEST(w, kCxxHandler); GUEST(w, kFinallyA);
  Thread t(w);
  const uint64_t r1 = t.ctx.r1.u64;

  SECTION("caught") {
    t.Run(w);
    CHECK(Joined() == "search cleanup:1 target nested returned catch after catch:5151");
    CHECK(t.ctx.r1.u64 == r1);
  }
  SECTION("exception inside the catch: the unwound frames are skipped") {
    rethrow = true;
    CHECK_THROWS_AS(t.Run(w), Stopped);
    CHECK(Joined() == "search cleanup:1 target nested returned catch search");
  }
}

TEST_CASE("Unhandled or uncontinuable exceptions stop", "[runtime][exception]") {
  World w;
  int32_t verdict = 0;
  w.Define(kOuter, kProlog, [&](PPCContext& ctx) {
    Enter(ctx);
    w.Raise(ctx, kOuter + 0x20, 0xE0000003, 1);
  }, {{kOuter + 0x10, kOuter + 0x24, kFilterA, kOuter + 0x80}});
  w.Define(kFilterA, {}, [&](PPCContext& ctx) { ctx.r3.s64 = verdict; });
  GUEST(w, kOuter); GUEST(w, kFilterA);
  Thread t(w);
  SECTION("no handler") { CHECK_THROWS_WITH(t.Run(w), "aucun gestionnaire"); }
  SECTION("noncontinuable") {
    verdict = -1;
    CHECK_THROWS_WITH(t.Run(w), "reprise demandée sur une exception non reprenable");
  }
}
