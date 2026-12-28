#include <runtime/system/guest_exception.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <string>

#include <fmt/format.h>

#include <runtime/logging.h>
#include <runtime/logging/assert.h>
#include <runtime/memory/utils.h>
#include <runtime/ppc/guest_unwind.h>
#include <runtime/system/function_dispatcher.h>
#include <runtime/system/xexception.h>
#include <runtime/system/xmemory.h>

namespace runtime::system {

namespace {

constexpr uint32_t kUnwinding = 0x2, kExitUnwind = 0x4, kTargetUnwind = 0x20, kNonContinuable = 0x1;
constexpr uint32_t kUnwindMask = 0x66;
constexpr uint32_t kStatusUnwind = 0xC0000027;
constexpr uint32_t kContinueExecution = 0, kContinueSearch = 1;
constexpr uint32_t kMaxFrames = 4096;

// CONTEXT invité.
constexpr uint32_t kCtxFlags = 0x0, kCtxMsr = 0x4, kCtxIar = 0x8, kCtxLr = 0xC, kCtxCtr = 0x10, kCtxGpr = 0x18, kCtxCr = 0x118,
                   kCtxXer = 0x11C, kCtxFpr = 0x128, kCtxVmx = 0x240;
constexpr uint32_t kCtxAll = 0x10000F;

// DISPATCHER_CONTEXT : les 4 premiers champs sont lus par le CRT, les 2 suivants par CSpecificHandler seulement.
constexpr uint32_t kDcControlPc = 0x0, kDcFunction = 0x4, kDcEstablisher = 0x8, kDcContext = 0xC, kDcFirstScope = 0x10, kDcTargetIp = 0x14,
                   kDcSize = 0x20;

PPCRegister& Gpr(PPCContext& c, uint32_t n) {
  // r3 est rangé en tête de PPCContext (premier argument et résultat).
  static constexpr PPCRegister PPCContext::* kGpr[32] = {
      &PPCContext::r0,  &PPCContext::r1,  &PPCContext::r2,  &PPCContext::r3,  &PPCContext::r4,  &PPCContext::r5,  &PPCContext::r6,
      &PPCContext::r7,  &PPCContext::r8,  &PPCContext::r9,  &PPCContext::r10, &PPCContext::r11, &PPCContext::r12, &PPCContext::r13,
      &PPCContext::r14, &PPCContext::r15, &PPCContext::r16, &PPCContext::r17, &PPCContext::r18, &PPCContext::r19, &PPCContext::r20,
      &PPCContext::r21, &PPCContext::r22, &PPCContext::r23, &PPCContext::r24, &PPCContext::r25, &PPCContext::r26, &PPCContext::r27,
      &PPCContext::r28, &PPCContext::r29, &PPCContext::r30, &PPCContext::r31};
  return c.*kGpr[n];
}
uint64_t Gpr(const PPCContext& c, uint32_t n) { return Gpr(const_cast<PPCContext&>(c), n).u64; }

static_assert(offsetof(PPCContext, f31) == offsetof(PPCContext, f0) + 31 * sizeof(PPCRegister));
static_assert(offsetof(PPCContext, v127) == offsetof(PPCContext, v0) + 127 * sizeof(PPCVRegister));
static_assert(offsetof(PPCContext, cr7) == offsetof(PPCContext, cr0) + 7 * sizeof(PPCCRRegister));
PPCRegister& Fpr(PPCContext& c, uint32_t n) { return (&c.f0)[n]; }
PPCVRegister& Vmx(PPCContext& c, uint32_t n) { return (&c.v0)[n]; }

uint32_t PackCr(const PPCContext& c) {
  uint32_t value = 0;
  for (uint32_t i = 0; i < 8; ++i) value = value << 4 | (&c.cr0)[i].raw();
  return value;
}
void UnpackCr(PPCContext& c, uint32_t value) {
  for (uint32_t i = 0; i < 8; ++i) (&c.cr0)[i].set_raw(value >> (28 - 4 * i) & 0xF);
}

// Registres invités seulement : l'état hôte de `to` (réservation, MXCSR, msr) reste celui du fil qui reprend.
void CopyGuestRegisters(PPCContext& to, const PPCContext& from) {
  for (uint32_t i = 0; i < 32; ++i) {
    Gpr(to, i).u64 = Gpr(from, i);
    Fpr(to, i) = (&from.f0)[i];
  }
  for (uint32_t i = 0; i < 128; ++i) Vmx(to, i) = (&from.v0)[i];
  for (uint32_t i = 0; i < 8; ++i) (&to.cr0)[i] = (&from.cr0)[i];
  to.lr = from.lr;
  to.ctr = from.ctr;
  to.xer = from.xer;
}

int32_t SignExtend16(uint32_t v) { return static_cast<int16_t>(v & 0xFFFF); }

// Valeur suivie pendant la relecture d'un prologue.
struct Value {
  enum Kind : uint8_t { kUnknown, kConst, kStack, kEntryGpr, kEntryLr, kEntryCr } kind = kUnknown;
  int32_t value = 0;  // constante, écart à r1 d'entrée, ou numéro de registre
};

struct Saved {
  int32_t offset = 0;
  uint8_t size = 0;  // 0 = non sauvé
};

struct Prologue {
  std::array<Value, 32> gpr;
  std::array<Saved, 32> saved_gpr{}, saved_fpr{};
  std::array<Saved, 128> saved_vmx{};
  Saved lr, cr;
  bool frame = false;  // r1 déjà abaissé, chaîne arrière écrite

  Prologue() {
    for (int32_t i = 0; i < 32; ++i) gpr[i] = {Value::kEntryGpr, i};
    gpr[1] = {Value::kStack, 0};
  }

  void SaveGpr(uint32_t source, const Value& address, int32_t displacement, uint8_t size) {
    if (address.kind != Value::kStack) return;
    const Saved slot{address.value + displacement, size};
    switch (gpr[source].kind) {
      case Value::kEntryLr: if (!lr.size) lr = slot; break;
      case Value::kEntryCr: if (!cr.size) cr = slot; break;
      case Value::kEntryGpr:
        if (static_cast<uint32_t>(gpr[source].value) == source && !saved_gpr[source].size) saved_gpr[source] = slot;
        break;
      default: break;
    }
  }

  static Value Add(const Value& a, const Value& b) {
    if (a.kind == Value::kConst && b.kind == Value::kConst) return {Value::kConst, a.value + b.value};
    if (a.kind == Value::kStack && b.kind == Value::kConst) return {Value::kStack, a.value + b.value};
    if (a.kind == Value::kConst && b.kind == Value::kStack) return {Value::kStack, a.value + b.value};
    return {};
  }

  // Effet d'une instruction hors branchement.
  void Step(uint32_t w) {
    const uint32_t op = w >> 26, rs = w >> 21 & 31, ra = w >> 16 & 31, rb = w >> 11 & 31, xo = w >> 1 & 0x3FF;
    const Value base = ra ? gpr[ra] : Value{Value::kConst, 0};
    switch (op) {
      case 14: gpr[rs] = Add(base, {Value::kConst, SignExtend16(w)}); return;                              // addi, li
      case 15: gpr[rs] = Add(base, {Value::kConst, static_cast<int32_t>(w << 16)}); return;                // addis, lis
      case 24:                                                                                             // ori
        if ((w & 0xFFFF) == 0) gpr[ra] = gpr[rs];
        else gpr[ra] = gpr[rs].kind == Value::kConst ? Value{Value::kConst, static_cast<int32_t>(gpr[rs].value | (w & 0xFFFF))} : Value{};
        return;
      case 36: SaveGpr(rs, base, SignExtend16(w), 4); return;                                              // stw
      case 37:                                                                                             // stwu
        SaveGpr(rs, base, SignExtend16(w), 4);
        gpr[ra] = Add(gpr[ra], {Value::kConst, SignExtend16(w)});
        if (ra == 1 && rs == 1) frame = true;
        return;
      case 62:                                                                                             // std, stdu
        SaveGpr(rs, base, SignExtend16(w & ~3u), 8);
        if ((w & 3) == 1) {
          gpr[ra] = Add(gpr[ra], {Value::kConst, SignExtend16(w & ~3u)});
          if (ra == 1 && rs == 1) frame = true;
        }
        return;
      case 54:                                                                                             // stfd
        if (base.kind == Value::kStack && !saved_fpr[rs].size) saved_fpr[rs] = {base.value + SignExtend16(w), 8};
        return;
      case 4:                                                                                              // stvx128
        if ((w & 0x7F3) == 0x1C3) SaveVmx(rs | (w >> 2 & 3) << 5, Add(base, gpr[rb]));
        return;
      case 31:
        switch (xo) {
          case 231: SaveVmx(rs, Add(base, gpr[rb])); return;                                               // stvx
          case 183:                                                                                        // stwux
            SaveGpr(rs, Add(base, gpr[rb]), 0, 4);
            gpr[ra] = Add(gpr[ra], gpr[rb]);
            if (ra == 1 && rs == 1) frame = true;
            return;
          case 339: gpr[rs] = (rb << 5 | ra) == 8 ? Value{Value::kEntryLr, 0} : Value{}; return;           // mfspr
          case 19: gpr[rs] = {Value::kEntryCr, 0}; return;                                                 // mfcr
          case 266: gpr[rs] = Add(gpr[ra], gpr[rb]); return;                                               // add
          case 444: gpr[ra] = rs == rb ? gpr[rs] : Value{}; return;                                        // or, mr
          case 151: case 149: case 407: case 215: case 663: case 727: case 467: return;                    // stwx, stdx…, mtspr
          case 24: case 536: case 792: case 824: case 28: case 60: case 124: case 316: case 412: case 26: case 58: case 922:
          case 954: case 986: gpr[ra] = {}; return;                                                        // logique, décalages : ra
          case 0: case 32: case 4: case 68: case 144: case 150: case 214: return;                          // comparaisons, pièges
          default: gpr[rs] = {}; return;
        }
      case 32: case 34: case 40: case 42: case 58: case 7: case 8: case 12: case 13: gpr[rs] = {}; return;  // chargements, arithmétique
      case 20: case 21: case 23: case 25: case 26: case 27: case 28: case 29: case 30: gpr[ra] = {}; return;
      default: return;
    }
  }

  void SaveVmx(uint32_t n, const Value& address) {
    if (address.kind == Value::kStack && !saved_vmx[n].size) saved_vmx[n] = {address.value & ~15, 16};
  }
};

}  // namespace

void (*GuestExceptions::stop_hook)(const char* reason) = nullptr;

template <typename T>
T GuestExceptions::Load(uint32_t address) const {
  return memory::load_and_swap<T>(memory_->TranslateVirtual(address));
}
template <typename T>
void GuestExceptions::Store(uint32_t address, T value) const {
  memory::store_and_swap<T>(memory_->TranslateVirtual(address), value);
}

bool GuestExceptions::Readable(uint32_t address, uint32_t size) const {
  if (address < 0x10000 || address + size < address) return false;
  for (const uint32_t at : {address, address + size - 1}) {
    auto* heap = memory_->LookupHeap(at);
    uint32_t protect = 0;
    if (!heap || !heap->QueryProtect(at, &protect) || !(protect & memory::kMemoryProtectRead)) return false;
  }
  return true;
}

void GuestExceptions::StoreContext(uint32_t address, const PPCContext& ctx, uint32_t iar) const {
  std::memset(memory_->TranslateVirtual(address), 0, kContextSize);
  Store<uint32_t>(address + kCtxFlags, kCtxAll);
  Store<uint32_t>(address + kCtxMsr, ctx.msr);
  Store<uint32_t>(address + kCtxIar, iar);
  Store<uint32_t>(address + kCtxLr, static_cast<uint32_t>(ctx.lr));
  Store<uint64_t>(address + kCtxCtr, ctx.ctr.u64);
  for (uint32_t i = 0; i < 32; ++i) {
    Store<uint64_t>(address + kCtxGpr + 8 * i, Gpr(ctx, i));
    Store<uint64_t>(address + kCtxFpr + 8 * i, (&ctx.f0)[i].u64);
  }
  Store<uint32_t>(address + kCtxCr, PackCr(ctx));
  Store<uint32_t>(address + kCtxXer, uint32_t(ctx.xer.so) << 31 | uint32_t(ctx.xer.ov) << 30 | uint32_t(ctx.xer.ca) << 29);
  auto* vmx = reinterpret_cast<uint8_t*>(memory_->TranslateVirtual(address + kCtxVmx));
  for (uint32_t i = 0; i < 128; ++i) std::reverse_copy((&ctx.v0)[i].u8, (&ctx.v0)[i].u8 + 16, vmx + 16 * i);
}

uint32_t GuestExceptions::LoadContext(uint32_t address, PPCContext& ctx) const {
  ctx.lr = Load<uint32_t>(address + kCtxLr);
  ctx.ctr.u64 = Load<uint64_t>(address + kCtxCtr);
  for (uint32_t i = 0; i < 32; ++i) {
    Gpr(ctx, i).u64 = Load<uint64_t>(address + kCtxGpr + 8 * i);
    Fpr(ctx, i).u64 = Load<uint64_t>(address + kCtxFpr + 8 * i);
  }
  UnpackCr(ctx, Load<uint32_t>(address + kCtxCr));
  const uint32_t xer = Load<uint32_t>(address + kCtxXer);
  ctx.xer.so = xer >> 31 & 1;
  ctx.xer.ov = xer >> 30 & 1;
  ctx.xer.ca = xer >> 29 & 1;
  const auto* vmx = reinterpret_cast<const uint8_t*>(memory_->TranslateVirtual(address + kCtxVmx));
  for (uint32_t i = 0; i < 128; ++i) std::reverse_copy(vmx + 16 * i, vmx + 16 * i + 16, Vmx(ctx, i).u8);
  return Load<uint32_t>(address + kCtxIar);
}

std::optional<GuestFunctionEntry> GuestExceptions::LookupFunction(uint32_t pc) const {
  const uint32_t image = dispatcher_->FindImageBase(pc);
  if (!image || !Readable(image, 0x1000) || Load<uint16_t>(image) != 0x4D5A) return std::nullopt;
  // En-tête PE : petit-boutiste, contrairement à `.pdata`.
  const auto le32 = [&](uint32_t address) { return __builtin_bswap32(Load<uint32_t>(address)); };
  const uint32_t pe = image + le32(image + 0x3C);
  if (!Readable(pe, 0x100) || Load<uint32_t>(pe) != 0x50450000) return std::nullopt;
  const uint32_t table = image + le32(pe + 0x18 + 0x60 + 3 * 8);
  uint32_t count = le32(pe + 0x18 + 0x60 + 3 * 8 + 4) / 8;
  if (!count || !Readable(table, count * 8)) return std::nullopt;
  while (count && !Load<uint32_t>(table + 8 * (count - 1))) --count;

  uint32_t low = 0, high = count;
  while (low < high) {
    const uint32_t middle = (low + high) / 2;
    if (Load<uint32_t>(table + 8 * middle) <= pc) low = middle + 1;
    else high = middle;
  }
  if (!low) return std::nullopt;
  const uint32_t entry = table + 8 * (low - 1), data = Load<uint32_t>(entry + 4);
  GuestFunctionEntry out{entry, Load<uint32_t>(entry), (data >> 8 & 0x3FFFFF) * 4, (data & 0xFF) * 4, (data >> 31) != 0};
  if (pc >= out.begin + out.length) return std::nullopt;
  return out;
}

bool GuestExceptions::VirtualUnwind(uint32_t pc, const PPCContext& ctx, GuestFrame& out) const {
  out.function = LookupFunction(pc);
  out.caller = ctx;
  const uint32_t r1 = ctx.r1.u32;
  if (!out.function) {
    out.establisher = r1;
    out.return_address = static_cast<uint32_t>(ctx.lr);
    return r1 != 0;
  }

  Prologue prologue;
  const uint32_t end = std::min(pc, out.function->begin + out.function->prolog);
  for (uint32_t at = out.function->begin; at < end; at += 4) {
    const uint32_t w = Load<uint32_t>(at);
    if ((w & 0xFC000003) != 0x48000001) {  // pas `bl`
      prologue.Step(w);
      continue;
    }
    // `bl` d'un prologue : __savegprlr, __savefpr, __savevmx, suivis jusqu'à leur `blr`. Autre fonction (sonde de pile) : elle
    // ne change que les registres volatils.
    const uint32_t target = at + (static_cast<int32_t>(w << 6) >> 6 & ~3);
    Prologue inlined = prologue;
    bool pure = false;
    for (uint32_t i = 0; i < 160 && Readable(target + 4 * i, 4); ++i) {
      const uint32_t h = Load<uint32_t>(target + 4 * i);
      if (h == 0x4E800020) { pure = true; break; }
      if (const uint32_t op = h >> 26; op == 16 || op == 18 || op == 19) break;
      inlined.Step(h);
    }
    if (pure) prologue = inlined;
    else for (const uint32_t n : {0, 3, 4, 5, 6, 7, 8, 9, 10, 11}) prologue.gpr[n] = {};
  }

  if (!Readable(r1, 4)) return false;
  const uint32_t entry = prologue.frame ? Load<uint32_t>(r1) : r1;
  if (entry < r1 || entry & 7 || entry - r1 > 0x1000000 || !Readable(entry, 4)) return false;
  out.establisher = entry;

  // lr : emplacement sauvé, sinon registre où le prologue l'a copié (`mflr r31`), sinon lr.
  uint32_t ret = static_cast<uint32_t>(ctx.lr);
  if (prologue.lr.size) {
    const uint32_t at = entry + prologue.lr.offset;
    if (!Readable(at, 8)) return false;
    ret = prologue.lr.size == 8 ? static_cast<uint32_t>(Load<uint64_t>(at)) : Load<uint32_t>(at);
  } else {
    for (uint32_t n = 14; n < 32; ++n)
      if (prologue.gpr[n].kind == Value::kEntryLr) ret = static_cast<uint32_t>(Gpr(ctx, n));
  }
  for (uint32_t n = 14; n < 32; ++n) {
    if (const Saved& s = prologue.saved_gpr[n]; s.size) {
      if (!Readable(entry + s.offset, s.size)) return false;
      Gpr(out.caller, n).u64 = s.size == 8 ? Load<uint64_t>(entry + s.offset) : Load<uint32_t>(entry + s.offset);
    }
    if (const Saved& s = prologue.saved_fpr[n]; s.size && Readable(entry + s.offset, 8)) Fpr(out.caller, n).u64 = Load<uint64_t>(entry + s.offset);
  }
  for (uint32_t n = 14; n < 128; ++n) {
    if (const Saved& s = prologue.saved_vmx[n]; s.size && Readable((entry + s.offset) & ~15u, 16)) {
      const auto* bytes = reinterpret_cast<const uint8_t*>(memory_->TranslateVirtual((entry + s.offset) & ~15u));
      std::reverse_copy(bytes, bytes + 16, Vmx(out.caller, n).u8);
    }
  }
  if (prologue.cr.size && Readable(entry + prologue.cr.offset, 4)) {
    const uint32_t now = PackCr(ctx), saved = Load<uint32_t>(entry + prologue.cr.offset + (prologue.cr.size == 8 ? 4 : 0));
    UnpackCr(out.caller, (now & ~0x00FFF000u) | (saved & 0x00FFF000u));  // cr2 à cr4 non volatils
  }
  out.caller.r1.u64 = entry;
  out.caller.lr = ret;
  out.return_address = ret;
  return true;
}

// Cadres de l'invité, du plus récent au plus ancien, à travers les appels hôte → invité.
struct GuestExceptions::Walker {
  const GuestExceptions& eh;
  PPCContext ctx;            // registres dans le cadre courant
  uint32_t pc = 0;           // instruction en cours (l'appel, pas son retour : les bornes de `__try` excluent leur fin)
  uint32_t first_scope = 0;
  uint32_t innermost_record = 0;  // premier GuestCallRecord à contexte de rechange franchi
  uint32_t count = 0;
  GuestFrame frame;

  Walker(const GuestExceptions& owner, const PPCContext& start) : eh(owner), ctx(start) {}

  // Entre dans le cadre où `lr` revient. Faux : bas de la pile.
  bool Enter(uint32_t lr) {
    first_scope = 0;
    while (lr == GuestCallRecord::kReturn) {
      const uint32_t at = ctx.r1.u32 + GuestCallRecord::kOffset;
      if (!eh.Readable(at, sizeof(GuestCallRecord))) return false;
      const auto* record = eh.memory_->TranslateVirtual<const GuestCallRecord*>(at);
      if (record->magic != GuestCallRecord::kMagic) return false;
      if (record->context && !innermost_record) innermost_record = at;
      if (record->active) {
        eh.LoadContext(record->context, ctx);
        pc = record->pc;
        first_scope = record->first_scope;
        return Describe();
      }
      if (record->caller_r1 <= ctx.r1.u32) return false;
      ctx.r1.u64 = record->caller_r1;
      lr = record->caller_lr;
      ctx.lr = lr;
    }
    if (lr < 0x10000 || !eh.dispatcher_->FindImageBase(lr - 4)) return false;
    pc = lr - 4;
    return Describe();
  }

  bool Describe() { return ++count <= kMaxFrames && eh.VirtualUnwind(pc, ctx, frame); }

  bool Next() {
    if (!frame.function && frame.return_address - 4 == pc) return false;  // fonction sans `.pdata` ailleurs qu'au sommet
    ctx = frame.caller;
    return Enter(frame.return_address);
  }

  uint32_t handler() const { return frame.function && frame.function->has_handler ? eh.Load<uint32_t>(frame.function->begin - 8) : 0; }
};

void GuestExceptions::Stop(const PPCContext& ctx, uint32_t record, const char* reason) const {
  if (stop_hook) stop_hook(reason);
  std::string text;
  if (record && Readable(record, sizeof(X_EXCEPTION_RECORD))) {
    const auto* r = memory_->TranslateVirtual<const X_EXCEPTION_RECORD*>(record);
    text = fmt::format("code {:08X}, drapeaux {:08X}, adresse {:08X}, paramètres [", static_cast<uint32_t>(r->code),
                       static_cast<uint32_t>(r->exception_flags), static_cast<uint32_t>(r->exception_address));
    for (uint32_t i = 0; i < std::min<uint32_t>(r->number_parameters, 15); ++i)
      text += fmt::format("{}{:08X}", i ? " " : "", static_cast<uint32_t>(r->exception_information[i]));
    text += "]";
  }
  std::string path;
  Walker walker(*this, ctx);
  bool more = walker.Enter(static_cast<uint32_t>(ctx.lr));
  for (int i = 0; more && i < 32; ++i, more = walker.Next())
    path += fmt::format(" {:08X}(+{:X})", walker.frame.function ? walker.frame.function->begin : walker.pc,
                        walker.frame.function ? walker.pc - walker.frame.function->begin : 0);
  RT_FATAL_CAT(::runtime::log::krnl(), "*** STOP: exception invitée : {} ; {} ; lr={:08X} ; pile :{}", reason, text,
               static_cast<uint32_t>(ctx.lr), path);
}

// Appel d'un gestionnaire sur la pile invitée, sous `stack`. GuestCallRecord déjà rempli par l'appelant, sauf magie et retour.
uint32_t GuestExceptions::Call(PPCContext& ctx, uint32_t function, uint32_t r3, uint32_t r4, uint32_t r5, uint32_t r6, uint32_t r12,
                               uint32_t stack) {
  PPCFunc* target = dispatcher_->GetFunction(function);
  if (!target) {
    RTKRNL_ERROR("exception invitée : gestionnaire {:08X} absent de la table des fonctions", function);
    Stop(ctx, 0, "gestionnaire non recompilé");
  }
  const uint64_t r1 = ctx.r1.u64, lr = ctx.lr;
  auto* record = memory_->TranslateVirtual<GuestCallRecord*>(stack - GuestCallRecord::kGap + GuestCallRecord::kOffset);
  record->magic = GuestCallRecord::kMagic;
  record->caller_lr = static_cast<uint32_t>(lr);
  record->caller_r1 = static_cast<uint32_t>(r1);
  ctx.r1.u64 = stack - GuestCallRecord::kGap;
  ctx.lr = GuestCallRecord::kReturn;
  ctx.r3.u64 = r3;
  ctx.r4.u64 = r4;
  ctx.r5.u64 = r5;
  ctx.r6.u64 = r6;
  ctx.r12.u64 = r12;
  target(ctx, memory_->virtual_membase());
  record->magic = 0;
  ctx.r1.u64 = r1;
  ctx.lr = lr;
  return ctx.r3.u32;
}

void GuestExceptions::RaiseException(PPCContext& ctx, uint32_t record) {
  const uint32_t lr = static_cast<uint32_t>(ctx.lr);
  auto* rec = memory_->TranslateVirtual<X_EXCEPTION_RECORD*>(record);
  rec->exception_address = lr;
  RTKRNL_INFO("RtlRaiseException : code {:08X}, drapeaux {:08X}, adresse {:08X}, paramètres [{:08X} {:08X} {:08X}]",
              static_cast<uint32_t>(rec->code), static_cast<uint32_t>(rec->exception_flags), lr,
              static_cast<uint32_t>(rec->exception_information[0]), static_cast<uint32_t>(rec->exception_information[1]),
              static_cast<uint32_t>(rec->exception_information[2]));

  // Sous r1 : CONTEXT de l'exception, CONTEXT de rechange (GuestCallRecord), DISPATCHER_CONTEXT.
  const uint32_t original = (ctx.r1.u32 - 0x100 - kContextSize) & ~15u, spare = original - kContextSize, dc = spare - kDcSize;
  StoreContext(original, ctx, lr);

  const PPCContext start = ctx;
  Walker walker(*this, start);
  for (bool more = walker.Enter(lr); more; more = walker.Next()) {
    const uint32_t handler = walker.handler();
    if (!handler) continue;
    Store<uint32_t>(dc + kDcControlPc, walker.pc);
    Store<uint32_t>(dc + kDcFunction, walker.frame.function->entry);
    Store<uint32_t>(dc + kDcEstablisher, walker.frame.establisher);
    Store<uint32_t>(dc + kDcContext, original);
    Store<uint32_t>(dc + kDcFirstScope, walker.first_scope);
    Store<uint32_t>(dc + kDcTargetIp, 0);
    auto* call = memory_->TranslateVirtual<GuestCallRecord*>(dc - GuestCallRecord::kGap + GuestCallRecord::kOffset);
    call->context = spare;
    call->active = 0;
    const uint32_t result = Call(ctx, handler, record, walker.frame.establisher, original, dc, 0, dc);
    if (result == kContinueSearch) continue;
    if (result != kContinueExecution) Stop(start, record, "résultat de gestionnaire inconnu");
    if (rec->exception_flags & kNonContinuable) Stop(start, record, "reprise demandée sur une exception non reprenable");
    if (LoadContext(original, ctx) != lr) Stop(start, record, "reprise à une autre adresse que celle de l'exception");
    ctx.lr = lr;
    return;
  }
  Stop(start, record, "aucun gestionnaire");
}

void GuestExceptions::Unwind(PPCContext& ctx, uint32_t target_frame, uint32_t target_ip, uint32_t record, uint64_t return_value) {
  const uint32_t lr = static_cast<uint32_t>(ctx.lr);
  const uint32_t frame_context = (ctx.r1.u32 - 0x100 - kContextSize) & ~15u, dc = frame_context - kDcSize,
                 own_record = dc - ((sizeof(X_EXCEPTION_RECORD) + 15) & ~15u);
  if (!record) {
    record = own_record;
    std::memset(memory_->TranslateVirtual(record), 0, sizeof(X_EXCEPTION_RECORD));
    Store<uint32_t>(record, kStatusUnwind);
    Store<uint32_t>(record + 0xC, lr);
  }
  auto* rec = memory_->TranslateVirtual<X_EXCEPTION_RECORD*>(record);
  uint32_t flags = rec->exception_flags | kUnwinding | (target_frame ? 0 : kExitUnwind);

  const PPCContext start = ctx;
  Walker walker(*this, start);
  bool more = walker.Enter(lr);
  for (; more; more = walker.Next()) {
    const uint32_t establisher = walker.frame.establisher;
    if (target_frame && establisher > target_frame) break;
    const bool target = target_frame && establisher == target_frame && walker.frame.function;
    if (target) {
      flags |= kTargetUnwind;
      walker.ctx.r3.u64 = return_value;
    }
    rec->exception_flags = flags;
    StoreContext(frame_context, walker.ctx, target ? target_ip : walker.pc + 4);
    if (const uint32_t handler = walker.handler()) {
      Store<uint32_t>(dc + kDcControlPc, walker.pc);
      Store<uint32_t>(dc + kDcFunction, walker.frame.function->entry);
      Store<uint32_t>(dc + kDcEstablisher, establisher);
      Store<uint32_t>(dc + kDcContext, frame_context);
      Store<uint32_t>(dc + kDcFirstScope, walker.first_scope);
      Store<uint32_t>(dc + kDcTargetIp, target_ip);
      auto* call = memory_->TranslateVirtual<GuestCallRecord*>(own_record - GuestCallRecord::kGap + GuestCallRecord::kOffset);
      // Exception levée par ce gestionnaire (`__finally`, destructeur) : elle repart de ce cadre, pas des cadres déjà déroulés.
      call->context = frame_context;
      call->active = 1;
      call->pc = walker.pc;
      call->first_scope = walker.first_scope;
      call->target_ip = target_ip;
      if (Call(ctx, handler, record, establisher, frame_context, dc, 0, own_record) != kContinueSearch)
        Stop(start, record, "résultat de gestionnaire inconnu pendant le déroulement");
    }
    if (!target) continue;

    PPCContext resumed = ctx;  // état hôte du fil
    const uint32_t ip = LoadContext(frame_context, resumed);
    if (resumed.r1.u32 == start.r1.u32 && ip == lr) {
      // `_UnwindNestedFrames` : le gestionnaire C++ a remis son propre contexte, RtlUnwind lui revient. Les cadres déroulés restent sur
      // la pile sous le `catch` : une exception levée par celui-ci doit les sauter.
      if (walker.innermost_record) {
        auto* call = memory_->TranslateVirtual<GuestCallRecord*>(walker.innermost_record);
        StoreContext(call->context, walker.ctx, walker.pc + 4);
        call->pc = walker.pc;
        call->first_scope = walker.first_scope;
        call->active = 1;
      }
      ctx = resumed;
      ctx.lr = lr;
      return;
    }
    RTKRNL_INFO("RtlUnwind : reprise en {:08X}, cadre {:08X}, code {:08X}", ip, target_frame, static_cast<uint32_t>(rec->code));
    throw ppc::GuestUnwind{target_frame, ip, std::make_shared<const PPCContext>(resumed)};
  }
  Stop(start, record, "cadre visé par RtlUnwind introuvable");
}

uint32_t GuestExceptions::CSpecificHandler(PPCContext& ctx, uint32_t record, uint32_t frame, uint32_t context, uint32_t dispatcher_context) {
  const uint32_t pc = Load<uint32_t>(dispatcher_context + kDcControlPc);
  const uint32_t begin = Load<uint32_t>(Load<uint32_t>(dispatcher_context + kDcFunction));
  const uint32_t table = Load<uint32_t>(begin - 4), count = Load<uint32_t>(table);
  const uint32_t flags = Load<uint32_t>(record + 4), target_ip = Load<uint32_t>(dispatcher_context + kDcTargetIp);
  const uint32_t locals = (ctx.r1.u32 - 0x40) & ~15u;
  // Portée : __try [0], fin [4], filtre ou __finally [8], corps du __except [C] (0 = __finally).
  const auto field = [&](uint32_t scope, uint32_t offset) { return Load<uint32_t>(table + 4 + 16 * scope + offset); };
  const auto contains = [&](uint32_t scope, uint32_t at) { return at >= field(scope, 0) && at < field(scope, 4); };

  for (uint32_t i = Load<uint32_t>(dispatcher_context + kDcFirstScope); i < count; ++i) {
    if (!contains(i, pc)) continue;
    const uint32_t filter = field(i, 8), body = field(i, 0xC);
    auto* call = memory_->TranslateVirtual<GuestCallRecord*>(locals - GuestCallRecord::kGap + GuestCallRecord::kOffset);
    call->context = 0;
    call->active = 0;
    if (!(flags & kUnwindMask)) {
      if (!body) continue;
      int32_t verdict = 1;
      if (filter != 1) {
        Store<uint32_t>(locals, record);
        Store<uint32_t>(locals + 4, context);
        verdict = static_cast<int32_t>(Call(ctx, filter, locals, frame, 0, 0, frame, locals));
      }
      if (verdict < 0) return kContinueExecution;
      if (verdict > 0) Unwind(ctx, frame, body, record, Load<uint32_t>(record));
      continue;
    }
    if (flags & kTargetUnwind) {
      // Reprise dans le même __try, ou dans le __except de celui-ci : les portées suivantes restent ouvertes.
      if (contains(i, target_ip) || (body && body == target_ip)) break;
    }
    if (body) continue;
    // Une exception levée par ce __finally ne doit pas le rappeler : portée suivante d'abord.
    auto* own = memory_->TranslateVirtual<GuestCallRecord*>(ctx.r1.u32 + GuestCallRecord::kOffset);
    if (static_cast<uint32_t>(ctx.lr) == GuestCallRecord::kReturn && own->magic == GuestCallRecord::kMagic && own->active)
      own->first_scope = i + 1;
    Call(ctx, filter, 1, frame, 0, 0, frame, locals);
  }
  return kContinueSearch;
}

}  // namespace runtime::system

namespace runtime::ppc {

bool GuestUnwind::Targets(uint32_t entry_sp, const uint32_t* resume_points, size_t count) const noexcept {
  return frame == entry_sp && std::find(resume_points, resume_points + count, ip) != resume_points + count;
}

void GuestUnwind::Restore(PPCContext& ctx) const noexcept { system::CopyGuestRegisters(ctx, *context); }

}  // namespace runtime::ppc

void rt_guest_resume(PPCContext& ctx, uint8_t* base) {
  const uint32_t frame = runtime::memory::load_and_swap<uint32_t>(base + ctx.r1.u32), ip = static_cast<uint32_t>(ctx.lr);
  RTKRNL_INFO("reprise après catch en {:08X}, cadre {:08X}", ip, frame);
  throw runtime::ppc::GuestUnwind{frame, ip, std::make_shared<const PPCContext>(ctx)};
}
