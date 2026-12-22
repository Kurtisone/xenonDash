/**
 * @file        kernel/crt/wstring.h
 *
 * @brief       Guest UTF-16 string operations (big-endian code units in guest
 *              memory). Argument order, counts and return values follow the C
 *              library functions of the same name.
 *
 * @copyright   Copyright (c) 2026 Tom Clay <tomc@tctechstuff.com>
 * @license     BSD 3-Clause License
 */
#pragma once

#include <cstddef>
#include <cstdint>

#include <runtime/types.h>

namespace runtime::kernel::crt {

// Code unit in host order. The guest wchar_t is unsigned.
inline uint16_t host_wchar(int16_t be) {
  return runtime::byte_swap(static_cast<uint16_t>(be));
}

inline uint32_t native_wcslen(const int16_t* str) {
  const int16_t* last = str;
  while (*last)
    ++last;
  return static_cast<uint32_t>(last - str);
}

inline int native_wcscmp(const int16_t* lhs, const int16_t* rhs) {
  while (*lhs && *lhs == *rhs) {
    lhs++;
    rhs++;
  }
  return int(host_wchar(*lhs)) - int(host_wchar(*rhs));
}

inline int native_wcsncmp(const int16_t* lhs, const int16_t* rhs, uint32_t count) {
  for (; count > 0; count--, lhs++, rhs++) {
    if (*lhs != *rhs)
      return int(host_wchar(*lhs)) - int(host_wchar(*rhs));
    if (!*lhs)
      return 0;
  }
  return 0;
}

inline int native_wcscoll(const int16_t* lhs, const int16_t* rhs) {
  if (lhs && rhs)
    return native_wcscmp(lhs, rhs);
  return 22;  // EINVAL
}

// `ch` comes from a register: host order, unlike the string.
inline int16_t* native_wcschr(const int16_t* str, uint16_t ch) {
  while (*str && host_wchar(*str) != ch)
    str++;
  return host_wchar(*str) == ch ? const_cast<int16_t*>(str) : nullptr;
}

inline int16_t* native_wcsrchr(const int16_t* str, uint16_t ch) {
  const int16_t* res = nullptr;
  for (;; str++) {
    if (host_wchar(*str) == ch)
      res = str;
    if (!*str)
      return const_cast<int16_t*>(res);
  }
}

inline int16_t* native_wcscpy(int16_t* dst, const int16_t* src) {
  int16_t* d = dst;
  while ((*d++ = *src++))
    ;
  return dst;
}

// Pads with zeros up to `count`; no terminator when `src` has `count` or more code units.
inline int16_t* native_wcsncpy(int16_t* dst, const int16_t* src, uint32_t count) {
  uint32_t i = 0;
  for (; i < count && src[i]; i++)
    dst[i] = src[i];
  for (; i < count; i++)
    dst[i] = 0;
  return dst;
}

inline uint32_t native_wcsncpy_s(int16_t* dst, uint32_t dstsz, const int16_t* src, uint32_t count) {
  if (!dst || !src || dstsz == 0)
    return 22;  // EINVAL
  uint32_t i = 0;
  for (; i < count && i + 1 < dstsz && src[i]; i++)
    dst[i] = src[i];
  dst[i] = 0;
  return i < count && src[i] ? 34 : 0;  // ERANGE
}

inline int16_t* native_wcsstr(const int16_t* haystack, const int16_t* needle) {
  if (!*needle)
    return const_cast<int16_t*>(haystack);
  for (; *haystack; haystack++) {
    const int16_t* h = haystack;
    const int16_t* n = needle;
    while (*h && *n && *h == *n) {
      h++;
      n++;
    }
    if (!*n)
      return const_cast<int16_t*>(haystack);
  }
  return nullptr;
}

}  // namespace runtime::kernel::crt
