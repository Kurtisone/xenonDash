// xenondash common - écriture d'un fichier de données sans état intermédiaire visible.
#ifndef XENONDASH_COMMON_SRC_DASH_FILE_H_
#define XENONDASH_COMMON_SRC_DASH_FILE_H_

#include <cstddef>
#include <filesystem>
#include <fstream>
#include <string_view>
#include <system_error>

namespace dash {

// Écrit un fichier voisin « .tmp », puis le renomme : disque plein ou arrêt en cours de route, l'ancien contenu reste en place.
// Faux en cas d'échec (le fichier temporaire est retiré).
inline bool WriteFileAtomic(const std::filesystem::path& path, const void* data, size_t size) {
  std::error_code ec, ignored;
  auto tmp = path;
  tmp += ".tmp";
  bool ok;
  {
    std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
    f.write(static_cast<const char*>(data), std::streamsize(size));
    f.flush();
    ok = bool(f);
  }
  if (ok) {
    std::filesystem::rename(tmp, path, ec);
    ok = !ec;
  }
  if (!ok) std::filesystem::remove(tmp, ignored);
  return ok;
}
inline bool WriteFileAtomic(const std::filesystem::path& path, std::string_view text) {
  return WriteFileAtomic(path, text.data(), text.size());
}

}  // namespace dash

#endif  // XENONDASH_COMMON_SRC_DASH_FILE_H_
