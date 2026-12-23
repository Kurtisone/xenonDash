/**
 * @file        codegen/register_liveness.cpp
 * @brief       Which condition/count/carry registers never cross a function boundary
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#include "register_liveness.h"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <fmt/format.h>

#include <runtime/codegen/binary_view.h>
#include <runtime/codegen/config.h>
#include <runtime/codegen/function_graph.h>
#include <runtime/codegen/function_scanner.h>
#include <runtime/memory/utils.h>

#include <ppc.h>

namespace runtime::codegen {
namespace {

using memory::load_and_swap;

// Bits 0-31: CR bits, numbered as in BI. Above: the other tracked registers.
using Mask = uint64_t;
constexpr Mask kCtr = Mask{1} << 32;
constexpr Mask kCarry = Mask{1} << 33;
constexpr Mask kReserved = Mask{1} << 34;

constexpr Mask Field(uint32_t crField) {
  return Mask{0xF} << (crField * 4);
}

struct Effects {
  Mask reads = 0;
  Mask writes = 0;
};

/// A missed write only keeps a register in ctx; a missed read would be a wrong program.
Effects EffectsOf(uint32_t w) {
  const uint32_t d = (w >> 21) & 31, a = (w >> 16) & 31, b = (w >> 11) & 31;
  const Mask fieldD = Field(d >> 2), fieldS = Field(a >> 2);
  const Mask record = (w & 1) ? Field(0) : 0;

  auto condition = [&](Effects e) {
    if (!(d & 0x10))
      e.reads |= Mask{1} << a;
    if (!(d & 0x04)) {
      e.reads |= kCtr;
      e.writes |= kCtr;
    }
    return e;
  };

  switch (PPC_OP(w)) {
    case 4:  // vcmp*. (VC form)
      return {0, ((w & 0x3F) == 0x06 && (w & 0x400)) ? Field(6) : 0};
    case 6: {  // vcmp*128.
      const uint32_t key = w & 0x390;
      const bool compare = key == 0x180 || key == 0x000 || key == 0x200 || key == 0x080 || key == 0x100;
      return {0, (compare && (w & 0x40)) ? Field(6) : 0};
    }
    case 8:   // subfic
    case 12:  // addic
      return {0, kCarry};
    case 13:  // addic.
      return {0, kCarry | Field(0)};
    case 10:  // cmpli
    case 11:  // cmpi
      return {0, fieldD};
    case PPC_OP_BC:
      return condition({});
    case 19:
      switch (PPC_XOP(w)) {
        case 0:  // mcrf
          return {fieldS, fieldD};
        case 16:  // bclr
          return condition({});
        case 528:  // bcctr
          return condition({kCtr, 0});
        case 33:   // crnor
        case 129:  // crandc
        case 193:  // crxor
        case 225:  // crnand
        case 257:  // crand
        case 289:  // creqv
        case 417:  // crorc
        case 449: {  // cror
          const bool constant = a == b && (PPC_XOP(w) == 193 || PPC_XOP(w) == 289);
          return {constant ? 0 : (Mask{1} << a) | (Mask{1} << b), Mask{1} << d};
        }
        default:
          return {};
      }
    case 20:  // rlwimi
    case 21:  // rlwinm
    case 23:  // rlwnm
    case 30:  // rld*
      return {0, record};
    case 28:  // andi.
    case 29:  // andis.
      return {0, Field(0)};
    case 31: {
      const uint32_t xo = PPC_XOP(w);
      const uint32_t spr = a | (b << 5);
      Mask fields = 0;  // FXM: bit 0 (msb) = cr0
      for (uint32_t i = 0; i < 8; ++i) {
        if (w & (0x80000u >> i))
          fields |= Field(i);
      }
      switch (xo) {
        case 0:   // cmp
        case 32:  // cmpl
          return {0, fieldD};
        case 19:  // mfocrf reads one field; mfcr: see the header
          return {(w & 0x100000) ? fields : 0, 0};
        case 144:  // mtcrf
          return {0, fields};
        case 339:  // mfspr
          return {spr == 9 ? kCtr : spr == 1 ? kCarry : 0, 0};
        case 467:  // mtspr
          return {0, spr == 9 ? kCtr : spr == 1 ? kCarry : 0};
        case 20:  // lwarx
        case 84:  // ldarx
          return {0, kReserved};
        case 150:  // stwcx.
        case 214:  // stdcx.
          return {kReserved, Field(0)};
        case 512:  // mcrxr
          return {kCarry, fieldD | kCarry};
        case 792:  // sraw
        case 794:  // srad
        case 824:  // srawi
        case 826:  // sradi
        case 827:
          return {0, kCarry | record};
        default:
          break;
      }
      switch (xo & 0x1FF) {  // bit 9 = OE
        case 8:              // subfc
        case 10:             // addc
          return {0, kCarry | record};
        case 136:  // subfe
        case 138:  // adde
        case 200:  // subfze
        case 202:  // addze
        case 232:  // subfme
        case 234:  // addme
          return {kCarry, kCarry | record};
        default:
          return {0, record};
      }
    }
    case 59:
      return {0, (w & 1) ? Field(1) : 0};
    case 63:
      if (PPC_XOP(w) == 0 || PPC_XOP(w) == 32 || PPC_XOP(w) == 64)  // fcmpu, fcmpo, mcrfs
        return {0, fieldD};
      return {0, (w & 1) ? Field(1) : 0};
    default:
      return {};
  }
}

struct Exposure {
  Mask mask;
  uint32_t function;
  uint32_t site;    // call the value would come from, 0 = function entry
  uint32_t callee;  // direct call target, 0 = unknown
};

struct Summary {
  Mask writes = 0;
  bool leaf = true;
};

/// Straight-line run of the emitted text.
struct Run {
  size_t begin, end;
  std::vector<size_t> next;
  Mask live = 0;
};

Summary AnalyzeFunction(const EmitContext& ctx, const FunctionNode& fn, std::vector<Exposure>& out) {
  struct Insn {
    uint32_t addr, word;
    const uint32_t* data;
  };
  // Same order as FunctionNode::emitCpp(): what falls through in the text falls through here.
  std::vector<Insn> code;
  std::unordered_map<uint32_t, size_t> at;
  for (const auto& block : fn.blocks()) {
    auto* data = reinterpret_cast<const uint32_t*>(ctx.binary.translate(block.base));
    if (!data)
      continue;
    for (uint32_t addr = block.base; addr < block.end(); addr += 4, ++data) {
      at.try_emplace(addr, code.size());
      code.push_back({addr, load_and_swap<uint32_t>(data), data});
    }
  }
  Summary summary;
  if (code.empty())
    return summary;

  std::unordered_map<uint32_t, std::vector<uint32_t>> tables;
  for (const auto& jt : fn.jumpTables())
    tables[jt.bctrAddress] = jt.targets;

  // Explicit successors of each instruction that has some, and whether it falls through.
  std::unordered_map<size_t, std::vector<size_t>> jumps;
  std::vector<bool> stops(code.size(), false);
  std::vector<bool> leaders(code.size() + 1, false);
  std::unordered_map<size_t, uint32_t> calls;  // index -> direct target, 0 = unknown
  leaders[0] = true;

  auto jump = [&](size_t from, uint32_t target) {
    auto it = at.find(target);
    if (it == at.end())
      return false;
    jumps[from].push_back(it->second);
    leaders[it->second] = true;
    return true;
  };

  for (size_t i = 0; i < code.size(); ++i) {
    const auto [addr, w, data] = code[i];
    const uint32_t op = PPC_OP(w), bo = (w >> 21) & 31;
    const bool always = (bo & 0x14) == 0x14;
    summary.writes |= EffectsOf(w).writes;

    if (op == PPC_OP_B || op == PPC_OP_BC) {
      const uint32_t disp = static_cast<uint32_t>(op == PPC_OP_B ? PPC_BI(w) : PPC_BD(w));
      const uint32_t target = PPC_BA(w) ? disp : addr + disp;
      if (PPC_BL(w)) {
        calls[i] = target;
      } else {
        if (!jump(i, target))
          summary.leaf = false;  // tail call
        stops[i] = op == PPC_OP_B || always;
        leaders[i + 1] = true;
      }
    } else if (op == 19 && (PPC_XOP(w) == 16 || PPC_XOP(w) == 528)) {
      if (PPC_BL(w)) {
        calls[i] = 0;
      } else {
        stops[i] = always;
        leaders[i + 1] = true;
        if (PPC_XOP(w) == 528) {
          auto config = ctx.config.switchTables.find(addr);
          auto known = tables.find(addr);
          std::vector<uint32_t> targets;
          if (config != ctx.config.switchTables.end()) {
            targets = config->second.targets;
          } else if (known != tables.end()) {
            targets = known->second;
          }
          if (auto late = FunctionScanner(ctx.binary).detect_late_jump_table(data, addr))
            targets.insert(targets.end(), late->targets.begin(), late->targets.end());
          bool inside = !targets.empty();
          for (uint32_t target : targets)
            inside &= jump(i, target);
          if (!inside)
            summary.leaf = false;
        }
      }
    }

    auto hook = ctx.config.midAsmHooks.find(addr);
    if (hook != ctx.config.midAsmHooks.end()) {
      for (uint32_t target : {hook->second.jumpAddress, hook->second.jumpAddressOnTrue,
                              hook->second.jumpAddressOnFalse}) {
        if (target != 0)
          jump(i, target);
      }
      leaders[i + 1] = true;
      summary.leaf = false;
    }
  }
  if (!calls.empty())
    summary.leaf = false;

  std::vector<Run> runs;
  std::unordered_map<size_t, size_t> runAt;
  for (size_t i = 0; i < code.size();) {
    size_t end = i + 1;
    while (end < code.size() && !leaders[end])
      ++end;
    runAt[i] = runs.size();
    runs.push_back({i, end, {}});
    i = end;
  }
  for (auto& run : runs) {
    if (auto it = jumps.find(run.end - 1); it != jumps.end()) {
      for (size_t target : it->second)
        run.next.push_back(runAt.at(target));
    }
    if (!stops[run.end - 1] && run.end < code.size())
      run.next.push_back(runAt.at(run.end));
  }

  auto walk = [&](const Run& run, bool report) {
    Mask live = 0;
    for (size_t next : run.next)
      live |= runs[next].live;
    for (size_t i = run.end; i-- > run.begin;) {
      if (report && live) {
        if (auto call = calls.find(i); call != calls.end())
          out.push_back({live, static_cast<uint32_t>(fn.base()), code[i].addr, call->second});
      }
      const Effects e = EffectsOf(code[i].word);
      live = (live & ~e.writes) | e.reads;
    }
    return live;
  };

  for (bool changed = true; changed;) {
    changed = false;
    for (size_t r = runs.size(); r-- > 0;) {
      const Mask live = walk(runs[r], false);
      if (live != runs[r].live) {
        runs[r].live = live;
        changed = true;
      }
    }
  }
  for (const auto& run : runs)
    walk(run, true);
  if (runs[0].live)
    out.push_back({runs[0].live, static_cast<uint32_t>(fn.base()), 0, 0});
  return summary;
}

}  // namespace

RegisterLiveness AnalyzeRegisterLiveness(const EmitContext& ctx,
                                         std::span<const FunctionNode* const> functions,
                                         size_t threads) {
  std::vector<Summary> summaries(functions.size());
  std::vector<std::vector<Exposure>> exposures(functions.size());
  std::atomic<size_t> next{0};
  auto worker = [&]() {
    constexpr size_t kChunk = 64;
    for (;;) {
      const size_t begin = next.fetch_add(kChunk, std::memory_order_relaxed);
      if (begin >= functions.size())
        return;
      for (size_t i = begin; i < std::min(begin + kChunk, functions.size()); ++i)
        summaries[i] = AnalyzeFunction(ctx, *functions[i], exposures[i]);
    }
  };
  std::vector<std::thread> pool;
  for (size_t t = 1; t < threads; ++t)
    pool.emplace_back(worker);
  worker();
  for (auto& thread : pool)
    thread.join();

  std::unordered_map<uint32_t, const Summary*> byAddress;
  for (size_t i = 0; i < functions.size(); ++i)
    byAddress[static_cast<uint32_t>(functions[i]->base())] = &summaries[i];

  RegisterLiveness result;
  Mask kept = 0;
  auto keep = [&](Mask mask, const std::string& why) {
    auto note = [&](Mask bits, const std::string& name, bool& flag) {
      if ((mask & bits) && flag) {
        flag = false;
        result.kept += fmt::format("{}{} ({})", result.kept.empty() ? "" : ", ", name, why);
      }
    };
    for (uint32_t i = 0; i < 8; ++i)
      note(Field(i), fmt::format("cr{}", i), result.localizable.cr[i]);
    note(kCtr, "ctr", result.localizable.ctr);
    note(kCarry, "xer", result.localizable.xer);
    note(kReserved, "reserved", result.localizable.reserved);
    kept |= mask;
  };

  for (const auto& list : exposures) {
    for (const auto& e : list) {
      Mask mask = e.mask;
      if (e.callee != 0) {
        auto callee = byAddress.find(e.callee);
        if (callee != byAddress.end()) {
          if (callee->second->leaf)
            mask &= callee->second->writes;
        } else if (ctx.graph.getFunction(e.callee)) {
          continue;  // import or host replacement, not emitted: neither writes these
        }
      }
      if (mask & ~kept) {
        keep(mask, e.site ? fmt::format("sub_{:08X} after the call at 0x{:08X}", e.function, e.site)
                          : fmt::format("sub_{:08X} on entry", e.function));
      }
    }
  }

  // A hook receives the register by reference and may expect what another hook left there.
  for (const auto& [address, hook] : ctx.config.midAsmHooks) {
    const std::string why = fmt::format("hook at 0x{:08X}", address);
    for (const auto& reg : hook.registers) {
      if (reg == "ctr")
        keep(kCtr, why);
      else if (reg == "xer")
        keep(kCarry, why);
      else if (reg == "reserved")
        keep(kReserved, why);
      else if (reg.size() == 3 && reg.starts_with("cr") && reg[2] >= '0' && reg[2] <= '7')
        keep(Field(reg[2] - '0'), why);
    }
  }
  return result;
}

}  // namespace runtime::codegen
