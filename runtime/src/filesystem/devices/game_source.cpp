// Voir runtime/filesystem/devices/game_source.h.
#include <runtime/filesystem/devices/game_source.h>

#include <sys/mman.h>
#include <unistd.h>

#include <algorithm>
#include <cstring>
#include <fstream>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include <fmt/format.h>

#include <runtime/filesystem/devices/disc_image_device.h>
#include <runtime/filesystem/devices/host_path_device.h>
#include <runtime/filesystem/devices/host_path_entry.h>
#include <runtime/filesystem/devices/stfs_container_device.h>
#include <runtime/filesystem/file.h>
#include <runtime/logging.h>

namespace runtime::filesystem {

std::unique_ptr<Device> CreateGameDevice(std::string_view mount_path, const std::filesystem::path& source, bool read_only) {
  std::error_code ec;
  std::unique_ptr<Device> device;
  if (std::filesystem::is_directory(source, ec)) {
    device = std::make_unique<HostPathDevice>(mount_path, source, read_only);
  } else if (std::filesystem::is_regular_file(source, ec)) {
    char magic[4] = {};
    std::ifstream(source, std::ios::binary).read(magic, sizeof(magic));
    if (!std::memcmp(magic, "CON ", 4) || !std::memcmp(magic, "LIVE", 4) || !std::memcmp(magic, "PIRS", 4))
      device = std::make_unique<StfsContainerDevice>(mount_path, source);
    else
      device = std::make_unique<DiscImageDevice>(mount_path, source);
  }
  if (!device || !device->Initialize()) return nullptr;
  return device;
}

std::filesystem::path HostFileFor(Entry* entry) {
  if (!entry || (entry->attributes() & kFileAttributeDirectory)) return {};
  if (auto* host = dynamic_cast<HostPathEntry*>(entry)) return host->host_path();

  static std::mutex mutex;
  static std::unordered_map<std::string, std::filesystem::path> copies;  // clé : entrée et taille ; le descripteur reste ouvert
  std::lock_guard lock(mutex);
  const std::string key = fmt::format("{}|{}", entry->absolute_path(), entry->size());
  if (auto it = copies.find(key); it != copies.end()) return it->second;

  const int fd = memfd_create("xd-paquet", MFD_CLOEXEC);
  if (fd < 0) return {};
  File* file = nullptr;
  if (XFAILED(entry->Open(FileAccess::kFileReadData, &file)) || !file) {
    close(fd);
    return {};
  }
  std::vector<uint8_t> chunk(1 << 20);
  size_t offset = 0;
  while (offset < entry->size()) {
    const size_t want = std::min(chunk.size(), entry->size() - offset);
    size_t got = 0;
    if (XFAILED(file->ReadSync({chunk.data(), want}, offset, &got)) || !got) break;
    if (write(fd, chunk.data(), got) != ssize_t(got)) break;
    offset += got;
  }
  file->Destroy();
  if (offset != entry->size()) {
    RTFS_ERROR("Copie en mémoire de {} incomplète ({} sur {} octets)", entry->absolute_path(), offset, entry->size());
    close(fd);
    return {};
  }
  return copies[key] = fmt::format("/proc/self/fd/{}", fd);
}

}  // namespace runtime::filesystem
