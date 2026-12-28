// Kernel exports whose result depends on a length: counted string compare, RC4 key size, truncated formatting.
#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#include <runtime/hook.h>
#include <runtime/memory/utils.h>
#include <runtime/system/xfile.h>
#include <runtime/system/xmemory.h>
#include <runtime/types.h>

#include "test_memory.h"

namespace runtime::kernel::xboxkrnl {
u32 RtlCompareStringN_entry(mapped_string string_1, u32 string_1_len, mapped_string string_2,
                            u32 string_2_len, u32 case_insensitive);
void XeCryptRc4_entry(mapped_void key, u32 key_size, mapped_void data, u32 size);
u32 RtlMultiByteToUnicodeSize_entry(mapped_u32 size_ptr, mapped_void source, u32 source_len);
u32 RtlUnicodeToMultiByteSize_entry(mapped_u32 size_ptr, mapped_void source, u32 source_len);
}  // namespace runtime::kernel::xboxkrnl

RT_EXTERN(__imp___vsnprintf);
RT_EXTERN(__imp___vsnwprintf);
RT_EXTERN(__imp___snwprintf);
RT_EXTERN(__imp___scprintf);
RT_EXTERN(__imp___vscprintf);
RT_EXTERN(__imp___scwprintf);

using namespace runtime;

namespace {
int Compare(const char* a, uint32_t a_len, const char* b, uint32_t b_len, bool no_case = false) {
  return int(kernel::xboxkrnl::RtlCompareStringN_entry(
      mapped_string(const_cast<char*>(a), 0), a_len,
      mapped_string(const_cast<char*>(b), 0), b_len, no_case));
}

std::string Rc4Hex(std::string key, std::string data) {
  kernel::xboxkrnl::XeCryptRc4_entry(mapped_void::from_host(key.data()), uint32_t(key.size()),
                                     mapped_void::from_host(data.data()), uint32_t(data.size()));
  std::string hex;
  for (unsigned char c : data) {
    char two[3];
    std::snprintf(two, sizeof(two), "%02X", c);
    hex += two;
  }
  return hex;
}
}  // namespace

TEST_CASE("RtlCompareStringN compares lengths once the common part is equal", "[kernel][rtl]") {
  constexpr uint32_t kTerminated = 0xFFFF;
  CHECK(Compare("Xbox", 4, "Xbox360", 7) < 0);
  CHECK(Compare("Xbox360", kTerminated, "Xbox", kTerminated) > 0);
  CHECK(Compare("Xbox360", 4, "Xbox", kTerminated) == 0);
  CHECK(Compare("Xbox", kTerminated, "Xbox", uint32_t(-1)) == 0);  // XAM passes -1: the length is 16-bit
  CHECK(Compare("abc", 3, "abd", 3) < 0);
  CHECK(Compare("DEFAULT.XEX", kTerminated, "default.xex", 11, true) == 0);
  CHECK(Compare("DEFAULT.XEX", kTerminated, "default.xex", 11) != 0);
}

TEST_CASE("XeCryptRc4 uses the whole key and nothing past it", "[kernel][crypt]") {
  // Published RC4 vectors, plus a 20-byte key (a full HMAC-SHA1, what XAM derives) whose last 4 bytes must count.
  CHECK(Rc4Hex("Key", "Plaintext") == "BBF316E8D940AF0AD3");
  CHECK(Rc4Hex("Wiki", "pedia") == "1021BF0420");
  CHECK(Rc4Hex("Secret", "Attack at dawn") == "45A01F645FC35B383552544B9BF5");
  CHECK(Rc4Hex("0123456789ABCDEFGHIJ", "data") != Rc4Hex("0123456789ABCDEF????", "data"));
}

TEST_CASE("_vsnprintf reports a truncated result", "[kernel][crt]") {
  std::vector<uint8_t> guest(0x1000);
  uint8_t* base = guest.data();
  constexpr uint32_t kFormat = 0x100, kOutput = 0x200, kArguments = 0x300;
  auto call = [&](auto* function, uint32_t capacity) {
    std::memset(base + kOutput, 0x55, 64);
    PPCContext ctx{};
    ctx.r3.u64 = kOutput;
    ctx.r4.u64 = capacity;
    ctx.r5.u64 = kFormat;
    ctx.r6.u64 = kArguments;
    function(ctx, base);
    return ctx.r3.s32;
  };

  std::memcpy(base + kFormat, "abcdef", 7);
  CHECK(call(__imp___vsnprintf, 16) == 6);
  CHECK(std::string(reinterpret_cast<char*>(base + kOutput)) == "abcdef");
  CHECK(call(__imp___vsnprintf, 6) == 6);  // exact fit: complete, not terminated
  CHECK(base[kOutput + 6] == 0x55);
  CHECK(call(__imp___vsnprintf, 4) == -1);
  CHECK(std::memcmp(base + kOutput, "abcd\x55", 5) == 0);

  const char wide[] = "\0a\0b\0c\0d\0e\0f\0";  // big-endian UTF-16
  std::memcpy(base + kFormat, wide, sizeof(wide));
  CHECK(call(__imp___vsnwprintf, 16) == 6);
  CHECK(call(__imp___vsnwprintf, 4) == -1);
  CHECK(std::memcmp(base + kOutput, "\0a\0b\0c\0d\x55", 9) == 0);
}

TEST_CASE("_snwprintf reads variadic arguments past r10 from the stack", "[kernel][crt]") {
  std::vector<uint8_t> guest(0x1000);
  uint8_t* base = guest.data();
  constexpr uint32_t kFormat = 0x100, kOutput = 0x200, kStack = 0x800;
  const char format[] = "\0%\0d\0%\0d\0%\0d\0%\0d\0%\0d\0 \0%\0d\0 \0%\0I\0006\0004\0d\0";  // big-endian UTF-16
  std::memcpy(base + kFormat, format, sizeof(format));

  PPCContext ctx{};
  ctx.r1.u64 = kStack;
  ctx.r3.u64 = kOutput;
  ctx.r4.u64 = 64;
  ctx.r5.u64 = kFormat;
  ctx.r6.u64 = 1, ctx.r7.u64 = 2, ctx.r8.u64 = 3, ctx.r9.u64 = 4, ctx.r10.u64 = 5;
  // 32-bit argument as compiled by the guest (`stw r11,84(r1)`), then a 64-bit one (`std` at 0x58).
  const uint8_t slots[] = {0xAA, 0xAA, 0xAA, 0xAA, 0, 0, 0x07, 0xEA, 0, 0, 0, 1, 0, 0, 0, 0};
  std::memcpy(base + kStack + 0x50, slots, sizeof(slots));
  __imp___snwprintf(ctx, base);

  std::string text;
  for (int i = 0; i < ctx.r3.s32; ++i) text += char(base[kOutput + 2 * i + 1]);
  CHECK(text == "12345 2026 4294967296");
}

TEST_CASE("_scprintf family returns the formatted length and writes nothing", "[kernel][crt]") {
  std::vector<uint8_t> guest(0x1000);
  uint8_t* base = guest.data();
  constexpr uint32_t kFormat = 0x100, kWide = 0x140, kArguments = 0x300;
  std::memcpy(base + kFormat, "n=%d!", 6);
  const char wide[] = "\0n\0=\0%\0d\0!\0";
  std::memcpy(base + kWide, wide, sizeof(wide));
  const uint8_t argument[] = {0, 0, 0, 0, 0, 0, 0x07, 0xEA};  // 2026
  std::memcpy(base + kArguments, argument, sizeof(argument));
  const auto before = guest;
  auto call = [&](auto* function, uint32_t format, uint64_t second) {
    PPCContext ctx{};
    ctx.r1.u64 = 0x800;
    ctx.r3.u64 = format;
    ctx.r4.u64 = second;
    function(ctx, base);
    return ctx.r3.s32;
  };
  CHECK(call(__imp___scprintf, kFormat, 2026) == 7);
  CHECK(call(__imp___vscprintf, kFormat, kArguments) == 7);
  CHECK(call(__imp___scwprintf, kWide, 2026) == 7);
  CHECK(call(__imp___scprintf, 0, 0) == -1);
  CHECK(guest == before);
}

TEST_CASE("Rtl size queries announce what the conversions write", "[kernel][rtl]") {
  be<uint32_t> size = 0;
  auto out = mapped_u32(&size, 0x1000);
  CHECK(kernel::xboxkrnl::RtlMultiByteToUnicodeSize_entry(out, mapped_void(), 5) == 0u);
  CHECK(uint32_t(size) == 10);
  CHECK(kernel::xboxkrnl::RtlUnicodeToMultiByteSize_entry(out, mapped_void(), 10) == 0u);
  CHECK(uint32_t(size) == 5);
}

TEST_CASE("Gathered write follows the page list and stops at the length", "[kernel][io]") {
  auto& memory = testing::GetTestMemory();
  const uint32_t block = memory.SystemHeapAlloc(0x4000, 0x1000);
  REQUIRE(block);
  const uint32_t pages[] = {block + 0x3000, block + 0x1000};  // out of order
  for (uint32_t i = 0; i < 2; ++i) {
    memory::store_and_swap<uint32_t>(memory.TranslateVirtual(block + 4 * i), pages[i]);
    std::memset(memory.TranslateVirtual(pages[i]), int(0xA0 + i), 0x1000);
  }
  const auto data = system::XFile::Gather(memory, block, 0x1000 + 16);
  REQUIRE(data.size() == 0x1010);
  CHECK((data[0] == 0xA0 && data[0xFFF] == 0xA0 && data[0x1000] == 0xA1 && data[0x100F] == 0xA1));
  CHECK(system::XFile::Gather(memory, block, 0).empty());
  memory.SystemHeapFree(block);
}
