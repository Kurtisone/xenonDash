// Host memory shared by the renderer's Vulkan device and the one that owns the window (native_gpu/src/vk_backend.cpp): each imports the same pages
// (VK_EXT_external_memory_host), so that a presented image never goes through the CPU. To include after the Vulkan functions of the file
// (volk or the loader): internal linkage, each device keeps its own.
#pragma once

#include <sys/mman.h>

#include <cstddef>
#include <memory>
#include <vector>

namespace ngpu_host_memory {

constexpr size_t kPage = 4096;

// Zeroed pages, released with the last reference; null on failure. `bytes` is rounded up to whole pages.
static inline std::shared_ptr<void> AllocatePages(size_t& bytes) {
  bytes = (bytes + kPage - 1) & ~(kPage - 1);
  void* p = mmap(nullptr, bytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (p == MAP_FAILED) return {};
  return std::shared_ptr<void>(p, [bytes](void* q) { munmap(q, bytes); });
}

// The physical device can import pages.
static inline bool Supported(VkPhysicalDevice physical) {
  uint32_t count = 0;
  vkEnumerateDeviceExtensionProperties(physical, nullptr, &count, nullptr);
  std::vector<VkExtensionProperties> extensions(count);
  vkEnumerateDeviceExtensionProperties(physical, nullptr, &count, extensions.data());
  bool found = false;
  for (const VkExtensionProperties& e : extensions) found |= !__builtin_strcmp(e.extensionName, VK_EXT_EXTERNAL_MEMORY_HOST_EXTENSION_NAME);
  if (!found) return false;
  VkPhysicalDeviceExternalMemoryHostPropertiesEXT host{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_MEMORY_HOST_PROPERTIES_EXT};
  VkPhysicalDeviceProperties2 properties{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &host};
  vkGetPhysicalDeviceProperties2(physical, &properties);
  return host.minImportedHostPointerAlignment <= kPage;
}

struct Import {
  VkBuffer buffer = VK_NULL_HANDLE;
  VkDeviceMemory memory = VK_NULL_HANDLE;
};

static inline void Release(VkDevice device, Import& import) {
  if (import.buffer) vkDestroyBuffer(device, import.buffer, nullptr);
  if (import.memory) vkFreeMemory(device, import.memory, nullptr);
  import = {};
}

// A buffer over whole pages (AllocatePages). False, with nothing created: extension not enabled on the device, or pages refused.
static inline bool ImportPages(VkPhysicalDevice physical, VkDevice device, void* pages, size_t bytes, VkBufferUsageFlags usage, Import& out) {
  const auto properties_of =
      reinterpret_cast<PFN_vkGetMemoryHostPointerPropertiesEXT>(vkGetDeviceProcAddr(device, "vkGetMemoryHostPointerPropertiesEXT"));
  if (!properties_of || !Supported(physical)) return false;
  constexpr VkExternalMemoryHandleTypeFlagBits kHandle = VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT;
  VkMemoryHostPointerPropertiesEXT pointer{VK_STRUCTURE_TYPE_MEMORY_HOST_POINTER_PROPERTIES_EXT};
  if (properties_of(device, kHandle, pages, &pointer) != VK_SUCCESS) return false;
  VkExternalMemoryBufferCreateInfo external{VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO};
  external.handleTypes = kHandle;
  VkBufferCreateInfo buffer{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, &external};
  buffer.size = bytes;
  buffer.usage = usage;
  Import made;
  if (vkCreateBuffer(device, &buffer, nullptr, &made.buffer) != VK_SUCCESS) return false;
  VkMemoryRequirements needs;
  vkGetBufferMemoryRequirements(device, made.buffer, &needs);
  VkPhysicalDeviceMemoryProperties memory;
  vkGetPhysicalDeviceMemoryProperties(physical, &memory);
  // Coherent, cached if possible: the CPU still reads the image to draw the console's menus over it.
  uint32_t type = ~0u;
  for (const VkMemoryPropertyFlags want :
       {VkMemoryPropertyFlags(VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT),
        VkMemoryPropertyFlags(VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)})
    for (uint32_t i = 0; i < memory.memoryTypeCount && type == ~0u; ++i)
      if (needs.memoryTypeBits & pointer.memoryTypeBits & (1u << i) && (memory.memoryTypes[i].propertyFlags & want) == want) type = i;
  VkImportMemoryHostPointerInfoEXT source{VK_STRUCTURE_TYPE_IMPORT_MEMORY_HOST_POINTER_INFO_EXT};
  source.handleType = kHandle;
  source.pHostPointer = pages;
  VkMemoryAllocateInfo allocate{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &source};
  allocate.allocationSize = bytes;
  allocate.memoryTypeIndex = type;
  if (type == ~0u || needs.size > bytes || vkAllocateMemory(device, &allocate, nullptr, &made.memory) != VK_SUCCESS ||
      vkBindBufferMemory(device, made.buffer, made.memory, 0) != VK_SUCCESS) {
    Release(device, made);
    return false;
  }
  out = made;
  return true;
}

}  // namespace ngpu_host_memory
