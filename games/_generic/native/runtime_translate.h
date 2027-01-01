// SPDX-License-Identifier: GPL-3.0-or-later
// Traduction pendant la partie des shaders absents du cache compile avec le jeu. Un titre peut compiler ses shaders a l'execution
// (Trials HD : sources HLSL dans ses paquets) : leur microcode n'existe alors qu'en memoire, aucun balayage ne le trouve, et la
// premiere partie n'affichait que le HUD (le decor attendait la reconstruction du lancement suivant). XenosRecomp, copie a cote de
// l'executable par tools/recipe_build.py, traduit le conteneur a la creation du shader (~60 ms, pendant les chargements du jeu).
// Traductions gardees dans <cache_root>/shader_runtime/<empreinte>/<cle>.s (masque u32 + SPIR-V smol-v) : le dossier survit aux
// reconstructions (mise a jour de l'AppImage), l'empreinte (shader_common.h + XenosRecomp) ecarte celles d'un autre traducteur.
// XD_RUNTIME_SHADERS=0 : desactive.

#pragma once

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

#include <fcntl.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

#include <smolv.h>

extern char** environ;

namespace xd_translate {

inline const std::filesystem::path& ExeDir() {
  static const std::filesystem::path dir = [] {
    std::error_code ec;
    return std::filesystem::read_symlink("/proc/self/exe", ec).parent_path();
  }();
  return dir;
}

// Racine des traductions gardees (XdFrontStart) ; vide : a cote de l'executable.
inline std::filesystem::path& CacheRoot() {
  static std::filesystem::path root;
  return root;
}

inline bool Available() {
  static const bool on = [] {
    const char* e = std::getenv("XD_RUNTIME_SHADERS");
    std::error_code ec;
    return !(e && e[0] == '0') && !ExeDir().empty() && std::filesystem::exists(ExeDir() / "XenosRecomp", ec) &&
           std::filesystem::exists(ExeDir() / "shader_common.h", ec);
  }();
  return on;
}

inline bool ReadTranslation(const std::filesystem::path& file, std::vector<uint8_t>& spirv) {
  FILE* f = std::fopen(file.c_str(), "rb");
  if (!f) return false;
  std::vector<uint8_t> data;
  uint8_t buffer[65536];
  for (size_t n; (n = std::fread(buffer, 1, sizeof(buffer), f)) > 0;) data.insert(data.end(), buffer, buffer + n);
  std::fclose(f);
  if (data.size() <= 4) return false;   // u32 : masque de specialisation
  const size_t size = smolv::GetDecodedBufferSize(data.data() + 4, data.size() - 4);
  if (!size) return false;
  spirv.resize(size);
  return smolv::Decode(data.data() + 4, data.size() - 4, spirv.data(), spirv.size());
}

// Le traducteur dans un processus separe (dxcompiler reste hors de celui du jeu) : un conteneur -> objs/<cle>_<conteneur>.s.
inline bool RunTranslator(const std::filesystem::path& work) {
  const std::string tool = (ExeDir() / "XenosRecomp").string(), in = (work / "in").string(), out = (work / "out.cpp").string(),
                    common = (ExeDir() / "shader_common.h").string();
  // modes de recipe_build.py (xenosrecomp_env) : cle = microcode, extension du rendu natif
  std::vector<std::string> env = {"XENOS_RECOMP_MICROCODE_KEY=1", "XENOS_RECOMP_NGPU=1", "XENOS_RECOMP_NO_ZSTD=1",
                                  "XENOS_RECOMP_THREADS=1", "XENOS_RECOMP_CACHE_DIR=" + (work / "objs").string()};
  std::vector<char*> envp;
  for (char** e = environ; *e; ++e)
    if (std::strncmp(*e, "XENOS_RECOMP_", 13) != 0 && std::strncmp(*e, "LD_PRELOAD=", 11) != 0) envp.push_back(*e);
  for (std::string& e : env) envp.push_back(e.data());
  envp.push_back(nullptr);
  char* argv[] = {const_cast<char*>(tool.c_str()), const_cast<char*>(in.c_str()), const_cast<char*>(out.c_str()),
                  const_cast<char*>(common.c_str()), nullptr};
  posix_spawn_file_actions_t actions;
  posix_spawn_file_actions_init(&actions);
  posix_spawn_file_actions_addopen(&actions, 1, "/dev/null", O_WRONLY, 0);
  pid_t pid = 0;
  const int rc = posix_spawn(&pid, tool.c_str(), &actions, nullptr, argv, envp.data());
  posix_spawn_file_actions_destroy(&actions);
  if (rc != 0) return false;
  int status = 0;
  while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {
  }
  return true;   // le resultat se lit dans le fichier : un autre code peut avoir recolte le processus
}

// SPIR-V du conteneur `container` (parties virtuelle puis physique) de cle `key` ; faux si le traducteur manque ou refuse.
inline bool Translate(uint64_t key, std::vector<uint8_t> container, std::vector<uint8_t>& spirv) {
  if (!Available() || container.size() < 0x24) return false;
  std::error_code ec;
  // Un sous-dossier par version de shader_common.h (contrat avec le rendu) et du traducteur.
  static const std::string contract = [] {
    uint64_t h = 0xCBF29CE484222325ull;   // FNV-1a
    for (const char* part : {"shader_common.h", "XenosRecomp"}) {
      if (FILE* f = std::fopen((ExeDir() / part).c_str(), "rb")) {
        uint8_t buffer[65536];
        for (size_t n; (n = std::fread(buffer, 1, sizeof(buffer), f)) > 0;)
          for (size_t i = 0; i < n; ++i) h = (h ^ buffer[i]) * 0x100000001B3ull;
        std::fclose(f);
      }
    }
    char text[20];
    std::snprintf(text, sizeof(text), "%016llx", static_cast<unsigned long long>(h));
    return std::string(text);
  }();
  const std::filesystem::path cache = (CacheRoot().empty() ? ExeDir() : CacheRoot()) / "shader_runtime" / contract;
  char name[32];
  std::snprintf(name, sizeof(name), "%016llX", static_cast<unsigned long long>(key));
  const std::filesystem::path kept = cache / (std::string(name) + ".s");
  if (ReadTranslation(kept, spirv)) return true;
  const std::filesystem::path work = cache / (std::string(name) + "." + std::to_string(getpid()) + "." + std::to_string(gettid()));
  std::filesystem::create_directories(work / "in", ec);
  container[3] &= 1;   // bit 4 (informations de debogage) : meme disposition, XenosRecomp ne connait que 0x102A1100/01 (scan_shaders.py)
  bool ok = false;
  if (FILE* f = std::fopen((work / "in" / "shader.bin").c_str(), "wb")) {
    const bool written = std::fwrite(container.data(), 1, container.size(), f) == container.size();
    if (std::fclose(f) == 0 && written && RunTranslator(work)) {
      for (std::filesystem::directory_iterator it(work / "objs", ec), end; !ec && it != end; it.increment(ec)) {
        if (it->path().extension() != ".s" || !ReadTranslation(it->path(), spirv)) continue;
        std::error_code rename_error;
        std::filesystem::rename(it->path(), kept, rename_error);
        ok = true;
        break;
      }
    }
  }
  std::filesystem::remove_all(work, ec);
  return ok;
}

}  // namespace xd_translate
