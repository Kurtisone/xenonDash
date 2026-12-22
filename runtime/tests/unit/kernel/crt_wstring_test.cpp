// Guest UTF-16 functions (kernel/crt/wstring.h): big-endian code units, C library semantics.
#include <catch2/catch_test_macros.hpp>

#include <string_view>
#include <vector>

#include "kernel/crt/wstring.h"

using namespace runtime::kernel::crt;

namespace {
// Zero-terminated guest string.
std::vector<int16_t> G(std::u16string_view s) {
  std::vector<int16_t> v;
  for (char16_t c : s)
    v.push_back(int16_t(runtime::byte_swap(uint16_t(c))));
  v.push_back(0);
  return v;
}
constexpr int16_t kFill = 0x5A5A;
}  // namespace

TEST_CASE("guest wide strings: length and search", "[kernel][crt]") {
  const auto s = G(u"C:\\a\\b");
  CHECK(native_wcslen(s.data()) == 6);
  CHECK(native_wcslen(G(u"").data()) == 0);
  CHECK(native_wcschr(s.data(), u'\\') == s.data() + 2);
  CHECK(native_wcsrchr(s.data(), u'\\') == s.data() + 4);
  CHECK(native_wcschr(s.data(), u'z') == nullptr);
  CHECK(native_wcsrchr(s.data(), u'z') == nullptr);
  CHECK(native_wcschr(s.data(), 0) == s.data() + 6);
  CHECK(native_wcsrchr(s.data(), 0) == s.data() + 6);
  CHECK(native_wcsstr(s.data(), G(u"a\\").data()) == s.data() + 3);
  CHECK(native_wcsstr(s.data(), G(u"b\\").data()) == nullptr);
}

TEST_CASE("guest wide strings: ordering on host values", "[kernel][crt]") {
  // 0x0100 vs 0x00FF: the raw big-endian words compare the other way round.
  CHECK(native_wcscmp(G(u"\u0100").data(), G(u"\u00FF").data()) > 0);
  CHECK(native_wcsncmp(G(u"a\u00FF").data(), G(u"a\u0100").data(), 2) < 0);
  CHECK(native_wcscmp(G(u"\uFF21").data(), G(u"A").data()) > 0);  // unsigned code units
  CHECK(native_wcscmp(G(u"abc").data(), G(u"abc").data()) == 0);
  CHECK(native_wcscmp(G(u"ab").data(), G(u"abc").data()) < 0);
  CHECK(native_wcsncmp(G(u"abX").data(), G(u"abY").data(), 2) == 0);
  CHECK(native_wcsncmp(G(u"a").data(), G(u"b").data(), 0) == 0);
}

TEST_CASE("guest wide strings: copies stay within their count", "[kernel][crt]") {
  const auto src = G(u"abcdef");
  {
    std::vector<int16_t> dst(8, kFill);
    CHECK(native_wcscpy(dst.data(), src.data()) == dst.data());  // C order: destination first
    CHECK(std::vector<int16_t>(dst.begin(), dst.begin() + 7) == src);
    CHECK(dst[7] == kFill);
  }
  {
    std::vector<int16_t> dst(8, kFill);  // source longer than count: no terminator, nothing beyond
    CHECK(native_wcsncpy(dst.data(), src.data(), 3) == dst.data());
    CHECK(dst[2] == src[2]);
    CHECK(dst[3] == kFill);
  }
  {
    std::vector<int16_t> dst(8, kFill);  // shorter: zero padding up to count only
    native_wcsncpy(dst.data(), G(u"ab").data(), 5);
    CHECK(dst[1] == src[1]);
    CHECK(dst[2] == 0);
    CHECK(dst[4] == 0);
    CHECK(dst[5] == kFill);
  }
  {
    std::vector<int16_t> dst(8, kFill);
    CHECK(native_wcsncpy_s(dst.data(), 4, src.data(), 6) == 34);
    CHECK(dst[2] == src[2]);
    CHECK(dst[3] == 0);
    CHECK(dst[4] == kFill);
    CHECK(native_wcsncpy_s(dst.data(), 8, src.data(), 6) == 0);
    CHECK(native_wcsncpy_s(nullptr, 8, src.data(), 6) == 22);
  }
}
