/**
 * @file        runtime/core/main_android.cpp
 * @brief       Android process setup shared by the runtime libraries
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#include <runtime/platform.h>
#if RT_PLATFORM_ANDROID

#include <runtime/main_android.h>
#include <runtime/memory/utils.h>
#include <runtime/thread.h>

namespace runtime {

void InitializeAndroid() {
  runtime::memory::AndroidInitialize();
  runtime::thread::AndroidInitialize();
}

void ShutdownAndroid() {
  runtime::thread::AndroidShutdown();
  runtime::memory::AndroidShutdown();
}

}  // namespace runtime

#endif  // RT_PLATFORM_ANDROID
