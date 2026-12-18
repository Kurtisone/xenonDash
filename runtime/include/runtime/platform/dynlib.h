/**
 * @file        platform/dynlib.h
 * @brief       Platform-agnostic dynamic library loading
 */
#pragma once

#include <cstdint>
#include <filesystem>

#include <runtime/platform.h>

namespace runtime::platform {

enum class SymbolResolution {
  // Resolve symbols on first use. Maps to RTLD_LAZY on POSIX; the only mode on
  // Windows.
  kLazy,
  // Resolve all symbols at load time. Load fails if any unresolved symbol
  // exists. Maps to RTLD_NOW on POSIX; the only mode on Windows.
  kImmediate,
};

class DynamicLibrary {
 public:
  DynamicLibrary() = default;
  ~DynamicLibrary();

  DynamicLibrary(const DynamicLibrary&) = delete;
  DynamicLibrary& operator=(const DynamicLibrary&) = delete;
  DynamicLibrary(DynamicLibrary&& other) noexcept;
  DynamicLibrary& operator=(DynamicLibrary&& other) noexcept;

  bool Load(const std::filesystem::path& path, SymbolResolution mode = SymbolResolution::kLazy);
  // Takes a reference to the library only if it is already loaded into the
  // process (for example injected by a tool); never loads it from disk.
  bool LoadIfAlreadyLoaded(const std::filesystem::path& path);
  void Close();
  explicit operator bool() const { return handle_ != nullptr; }

  void* GetRawSymbol(const char* name) const;

  template <typename T>
  T GetSymbol(const char* name) const {
    return reinterpret_cast<T>(GetRawSymbol(name));
  }

 private:
  void* handle_ = nullptr;
};

namespace lib_names {


inline constexpr const char* kVulkanLoader = "libvulkan.so.1";
inline constexpr const char* kRenderDoc = "librenderdoc.so";
inline constexpr const char* kSpirvToolsSdkPath = "bin/libSPIRV-Tools-shared.so";


}  // namespace lib_names

}  // namespace runtime::platform
