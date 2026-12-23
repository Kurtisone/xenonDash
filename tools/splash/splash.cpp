// SPDX-License-Identifier: GPL-3.0-or-later
// xd_splash: AppImage launch screen (tools/appimage/AppRun). Follows the session log, shows steps and remaining time,
// quits at the Dashboard's first presented frame. CPU drawing copied into a Vulkan swapchain.
//   xd_splash --log FILE [--times FILE] [--font FILE] [--windowed]
//   xd_splash --log FILE --capture out.ppm [--size WxH] [--font FILE]   one frame without window (visual check)
#include <SDL3/SDL.h>
#include <SDL3/SDL_vulkan.h>
#include <unistd.h>
#include <vulkan/vulkan.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "splash_draw.h"

namespace {

// Lignes complètes ajoutées au journal depuis la dernière lecture.
class Tail {
 public:
  explicit Tail(std::string path) : path_(std::move(path)) {}
  template <class F>
  void Read(F f) {
    std::ifstream in(path_, std::ios::binary);
    if (!in || !in.seekg(pos_)) return;
    for (std::string line; std::getline(in, line);) {
      if (in.eof()) break;  // ligne pas encore terminée
      pos_ = in.tellg();
      f(line);
    }
  }

 private:
  std::string path_;
  std::streamoff pos_ = 0;
};

class Presenter {
 public:
  bool Init(SDL_Window* window) {
    window_ = window;
    Uint32 n = 0;
    const char* const* ext = SDL_Vulkan_GetInstanceExtensions(&n);
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.apiVersion = VK_API_VERSION_1_0;
    VkInstanceCreateInfo ic{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    ic.pApplicationInfo = &app;
    ic.enabledExtensionCount = n;
    ic.ppEnabledExtensionNames = ext;
    if (!ext || vkCreateInstance(&ic, nullptr, &instance_) != VK_SUCCESS) return false;
    if (!SDL_Vulkan_CreateSurface(window, instance_, nullptr, &surface_)) return false;
    uint32_t count = 0;
    vkEnumeratePhysicalDevices(instance_, &count, nullptr);
    std::vector<VkPhysicalDevice> devices(count);
    vkEnumeratePhysicalDevices(instance_, &count, devices.data());
    for (VkPhysicalDevice d : devices) {
      uint32_t q = 0;
      vkGetPhysicalDeviceQueueFamilyProperties(d, &q, nullptr);
      std::vector<VkQueueFamilyProperties> families(q);
      vkGetPhysicalDeviceQueueFamilyProperties(d, &q, families.data());
      for (uint32_t i = 0; i < q && !physical_; i++) {
        VkBool32 present = VK_FALSE;
        vkGetPhysicalDeviceSurfaceSupportKHR(d, i, surface_, &present);
        if (present && (families[i].queueFlags & VK_QUEUE_GRAPHICS_BIT)) physical_ = d, family_ = i;
      }
    }
    if (!physical_) return false;
    const float priority = 1;
    VkDeviceQueueCreateInfo qc{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    qc.queueFamilyIndex = family_;
    qc.queueCount = 1;
    qc.pQueuePriorities = &priority;
    const char* swapchain = VK_KHR_SWAPCHAIN_EXTENSION_NAME;
    VkDeviceCreateInfo dc{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    dc.queueCreateInfoCount = 1;
    dc.pQueueCreateInfos = &qc;
    dc.enabledExtensionCount = 1;
    dc.ppEnabledExtensionNames = &swapchain;
    if (vkCreateDevice(physical_, &dc, nullptr, &device_) != VK_SUCCESS) return false;
    vkGetDeviceQueue(device_, family_, 0, &queue_);
    VkCommandPoolCreateInfo pc{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pc.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    pc.queueFamilyIndex = family_;
    if (vkCreateCommandPool(device_, &pc, nullptr, &pool_) != VK_SUCCESS) return false;
    VkCommandBufferAllocateInfo ca{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    ca.commandPool = pool_;
    ca.commandBufferCount = 1;
    vkAllocateCommandBuffers(device_, &ca, &cmd_);
    VkSemaphoreCreateInfo sc{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    vkCreateSemaphore(device_, &sc, nullptr, &acquired_);
    vkCreateSemaphore(device_, &sc, nullptr, &copied_);
    return Recreate();
  }

  int width() const { return int(extent_.width); }
  int height() const { return int(extent_.height); }

  bool Recreate() {
    vkDeviceWaitIdle(device_);
    VkSurfaceCapabilitiesKHR caps{};
    if (vkGetPhysicalDeviceSurfaceCapabilitiesKHR(physical_, surface_, &caps) != VK_SUCCESS) return false;
    VkExtent2D e = caps.currentExtent;
    if (e.width == 0xFFFFFFFFu) {  // Wayland : la taille est celle de la fenêtre
      int w = 0, h = 0;
      SDL_GetWindowSizeInPixels(window_, &w, &h);
      e = {uint32_t(std::max(w, 1)), uint32_t(std::max(h, 1))};
    }
    if (!e.width || !e.height) return false;
    uint32_t n = 0;
    vkGetPhysicalDeviceSurfaceFormatsKHR(physical_, surface_, &n, nullptr);
    std::vector<VkSurfaceFormatKHR> formats(n);
    vkGetPhysicalDeviceSurfaceFormatsKHR(physical_, surface_, &n, formats.data());
    if (formats.empty()) return false;
    VkSurfaceFormatKHR format = formats[0];
    for (const auto& f : formats)
      if (f.format == VK_FORMAT_B8G8R8A8_UNORM) format = f;
    swap_rb_ = format.format == VK_FORMAT_R8G8B8A8_UNORM || format.format == VK_FORMAT_R8G8B8A8_SRGB;
    if (!(caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_DST_BIT)) return false;
    VkSwapchainCreateInfoKHR sc{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
    sc.surface = surface_;
    sc.minImageCount = caps.maxImageCount ? std::min(caps.minImageCount + 1, caps.maxImageCount) : caps.minImageCount + 1;
    sc.imageFormat = format.format;
    sc.imageColorSpace = format.colorSpace;
    sc.imageExtent = e;
    sc.imageArrayLayers = 1;
    sc.imageUsage = VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    sc.preTransform = caps.currentTransform;
    sc.compositeAlpha = (caps.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR) ? VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR
                                                                                           : VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR;
    sc.presentMode = VK_PRESENT_MODE_FIFO_KHR;
    sc.clipped = VK_TRUE;
    sc.oldSwapchain = swapchain_;
    VkSwapchainKHR next = VK_NULL_HANDLE;
    if (vkCreateSwapchainKHR(device_, &sc, nullptr, &next) != VK_SUCCESS) return false;
    if (swapchain_) vkDestroySwapchainKHR(device_, swapchain_, nullptr);
    swapchain_ = next;
    extent_ = e;
    vkGetSwapchainImagesKHR(device_, swapchain_, &n, nullptr);
    images_.resize(n);
    vkGetSwapchainImagesKHR(device_, swapchain_, &n, images_.data());
    return Staging(VkDeviceSize(e.width) * e.height * 4);
  }

  // Copie l'image dessinée (même taille que la swapchain) à l'écran. Attente bornée : fenêtre masquée = image sautée.
  void Present(const std::vector<uint32_t>& pixels) {
    uint32_t index = 0;
    const VkResult a = vkAcquireNextImageKHR(device_, swapchain_, 100000000, acquired_, VK_NULL_HANDLE, &index);
    if (a == VK_ERROR_OUT_OF_DATE_KHR) {
      Recreate();
      return;
    }
    if (a != VK_SUCCESS && a != VK_SUBOPTIMAL_KHR) return;
    const size_t n = std::min(pixels.size(), size_t(extent_.width) * extent_.height);
    if (swap_rb_) {
      uint32_t* out = static_cast<uint32_t*>(mapped_);
      for (size_t i = 0; i < n; i++)
        out[i] = (pixels[i] & 0xFF00FF00u) | ((pixels[i] >> 16) & 0xFF) | ((pixels[i] & 0xFF) << 16);
    } else {
      std::memcpy(mapped_, pixels.data(), n * 4);
    }
    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    vkBeginCommandBuffer(cmd_, &bi);
    Barrier(images_[index], VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkBufferImageCopy copy{};
    copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    copy.imageExtent = {extent_.width, extent_.height, 1};
    vkCmdCopyBufferToImage(cmd_, buffer_, images_[index], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
    Barrier(images_[index], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
    vkEndCommandBuffer(cmd_);
    const VkPipelineStageFlags stage = VK_PIPELINE_STAGE_TRANSFER_BIT;
    VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    si.waitSemaphoreCount = 1;
    si.pWaitSemaphores = &acquired_;
    si.pWaitDstStageMask = &stage;
    si.commandBufferCount = 1;
    si.pCommandBuffers = &cmd_;
    si.signalSemaphoreCount = 1;
    si.pSignalSemaphores = &copied_;
    vkQueueSubmit(queue_, 1, &si, VK_NULL_HANDLE);
    VkPresentInfoKHR pi{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
    pi.waitSemaphoreCount = 1;
    pi.pWaitSemaphores = &copied_;
    pi.swapchainCount = 1;
    pi.pSwapchains = &swapchain_;
    pi.pImageIndices = &index;
    const VkResult p = vkQueuePresentKHR(queue_, &pi);
    vkQueueWaitIdle(queue_);
    if (p == VK_ERROR_OUT_OF_DATE_KHR || p == VK_SUBOPTIMAL_KHR) Recreate();
  }

 private:
  SDL_Window* window_ = nullptr;
  VkInstance instance_ = VK_NULL_HANDLE;
  VkSurfaceKHR surface_ = VK_NULL_HANDLE;
  VkPhysicalDevice physical_ = VK_NULL_HANDLE;
  uint32_t family_ = 0;
  VkDevice device_ = VK_NULL_HANDLE;
  VkQueue queue_ = VK_NULL_HANDLE;
  VkCommandPool pool_ = VK_NULL_HANDLE;
  VkCommandBuffer cmd_ = VK_NULL_HANDLE;
  VkSemaphore acquired_ = VK_NULL_HANDLE, copied_ = VK_NULL_HANDLE;
  VkSwapchainKHR swapchain_ = VK_NULL_HANDLE;
  VkExtent2D extent_{};
  std::vector<VkImage> images_;
  VkBuffer buffer_ = VK_NULL_HANDLE;
  VkDeviceMemory memory_ = VK_NULL_HANDLE;
  void* mapped_ = nullptr;
  bool swap_rb_ = false;

  bool Staging(VkDeviceSize size) {
    if (buffer_) vkDestroyBuffer(device_, buffer_, nullptr);
    if (memory_) vkFreeMemory(device_, memory_, nullptr);
    VkBufferCreateInfo bc{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bc.size = size;
    bc.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    if (vkCreateBuffer(device_, &bc, nullptr, &buffer_) != VK_SUCCESS) return false;
    VkMemoryRequirements req{};
    vkGetBufferMemoryRequirements(device_, buffer_, &req);
    VkPhysicalDeviceMemoryProperties props{};
    vkGetPhysicalDeviceMemoryProperties(physical_, &props);
    const VkMemoryPropertyFlags want = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    for (uint32_t i = 0; i < props.memoryTypeCount; i++) {
      if (!(req.memoryTypeBits & (1u << i)) || (props.memoryTypes[i].propertyFlags & want) != want) continue;
      VkMemoryAllocateInfo ma{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
      ma.allocationSize = req.size;
      ma.memoryTypeIndex = i;
      return vkAllocateMemory(device_, &ma, nullptr, &memory_) == VK_SUCCESS &&
             vkBindBufferMemory(device_, buffer_, memory_, 0) == VK_SUCCESS &&
             vkMapMemory(device_, memory_, 0, size, 0, &mapped_) == VK_SUCCESS;
    }
    return false;
  }

  void Barrier(VkImage image, VkImageLayout from, VkImageLayout to) {
    VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    b.oldLayout = from;
    b.newLayout = to;
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = image;
    b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    b.srcAccessMask = from == VK_IMAGE_LAYOUT_UNDEFINED ? 0 : VK_ACCESS_TRANSFER_WRITE_BIT;
    b.dstAccessMask = to == VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL ? VK_ACCESS_TRANSFER_WRITE_BIT : 0;
    vkCmdPipelineBarrier(cmd_, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
  }
};

bool LoadFont(splash::Font& font, const std::string& wanted) {
  for (const char* p : {wanted.c_str(), "/usr/share/fonts/noto/NotoSans-Regular.ttf",
                        "/usr/share/fonts/truetype/noto/NotoSans-Regular.ttf", "/usr/share/fonts/Adwaita/AdwaitaSans-Regular.ttf",
                        "/usr/share/fonts/TTF/DejaVuSans.ttf", "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf"})
    if (*p && font.Load(p)) return true;
  return false;
}

double Now() {
  static const auto start = std::chrono::steady_clock::now();
  return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
}

}  // namespace

int main(int argc, char** argv) {
  std::string log, times, font, capture;
  bool windowed = false;
  int cw = 1280, ch = 720;
  for (int i = 1; i < argc; i++) {
    const std::string a = argv[i];
    const bool more = i + 1 < argc;
    if (a == "--log" && more) log = argv[++i];
    else if (a == "--times" && more) times = argv[++i];
    else if (a == "--font" && more) font = argv[++i];
    else if (a == "--capture" && more) capture = argv[++i];
    else if (a == "--size" && more) std::sscanf(argv[++i], "%dx%d", &cw, &ch);
    else if (a == "--windowed") windowed = true;
  }
  if (log.empty()) {
    std::fprintf(stderr, "usage: xd_splash --log FILE [--times FILE] [--font FILE] [--windowed] [--capture out.ppm [--size WxH]]\n");
    return 2;
  }
  splash::Model model;
  if (!times.empty()) model.times.Load(times);
  splash::Scene scene;
  scene.log_path = log;
  if (!LoadFont(scene.font, font)) {
    std::fprintf(stderr, "[splash] aucune police trouvée : pas d'écran de lancement\n");
    return 1;
  }
  Tail tail(log);
  auto feed = [&](const std::string& line) { model.Feed(line, Now()); };

  if (!capture.empty()) {
    tail.Read(feed);
    splash::Canvas cv;
    cv.Resize(cw, ch);
    scene.Draw(cv, model, Now() + 2);
    std::ofstream out(capture, std::ios::binary);
    out << "P6\n" << cw << ' ' << ch << "\n255\n";
    for (uint32_t p : cv.px) out << char(p >> 16) << char(p >> 8) << char(p);
    return out ? 0 : 1;
  }

  // Journal lu dès maintenant dans son fil : les lignes écrites pendant l'ouverture de la fenêtre gardent leur instant.
  std::mutex lock;  // model
  std::atomic<bool> stop{false};
  std::jthread reader([&] {
    while (!stop) {
      {
        const std::lock_guard guard(lock);
        tail.Read(feed);
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
  });
  struct Stop {
    std::atomic<bool>& flag;
    ~Stop() { flag = true; }  // détruit avant `reader`, qui attend son fil
  } stopper{stop};

  SDL_SetAppMetadata("XenonDash", nullptr, "xenondash");
  if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD) && !SDL_Init(SDL_INIT_VIDEO)) {
    std::fprintf(stderr, "[splash] SDL : %s\n", SDL_GetError());
    return 1;
  }
  SDL_Rect screen{0, 0, 960, 540};
  if (!windowed) SDL_GetDisplayBounds(SDL_GetPrimaryDisplay(), &screen);  // sans gestionnaire de fenêtres : taille de l'écran quand même
  SDL_Window* window = SDL_CreateWindow("XenonDash", screen.w, screen.h,
                                        SDL_WINDOW_VULKAN | SDL_WINDOW_RESIZABLE | (windowed ? 0 : SDL_WINDOW_FULLSCREEN));
  Presenter presenter;
  if (!window || !presenter.Init(window)) {
    std::fprintf(stderr, "[splash] affichage impossible : %s\n", SDL_GetError());
    return 1;
  }
  SDL_HideCursor();

  const pid_t parent = getppid();
  splash::Canvas cv;
  double failed_since = 0;
  bool running = true;
  while (running) {
    const double frame = Now();
    for (SDL_Event e; SDL_PollEvent(&e);) {
      if (e.type == SDL_EVENT_QUIT) running = false;
      else if (e.type == SDL_EVENT_GAMEPAD_ADDED) SDL_OpenGamepad(e.gdevice.which);
      else if (e.type == SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED) presenter.Recreate();
      else if (model.failed() && (e.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN || e.type == SDL_EVENT_MOUSE_BUTTON_DOWN ||
                                  e.type == SDL_EVENT_KEY_DOWN))
        running = false;
    }
    std::unique_lock guard(lock);
    if (model.done()) break;
    if (model.failed()) {
      if (failed_since == 0) failed_since = frame;
      else if (frame - failed_since > 120) break;  // personne devant l'écran : ne pas retenir le lanceur
    }
    if (getppid() != parent) break;  // AppRun disparu (arrêt demandé)
    if (presenter.width() > 0) {
      if (cv.w != presenter.width() || cv.h != presenter.height()) cv.Resize(presenter.width(), presenter.height());
      scene.Draw(cv, model, Now());
      guard.unlock();
      presenter.Present(cv.px);
    }
    // 30 images/s au plus : le processeur est laissé à la traduction des shaders
    const double spent = Now() - frame;
    if (spent < 1.0 / 30) SDL_Delay(Uint32((1.0 / 30 - spent) * 1000));
  }
  stop = true;
  reader.join();
  if (!times.empty()) model.times.Save(times);
  // le système libère les objets Vulkan : détruire la surface pendant que le Dashboard prend l'écran n'apporte rien
  SDL_Quit();
  return 0;
}
