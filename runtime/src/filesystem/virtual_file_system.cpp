/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2020 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 *
 * @modified    Tom Clay, 2026 - Adapted for Runtime runtime
 */

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

#include <runtime/filesystem/vfs.h>
#include <runtime/logging.h>
#include <runtime/string.h>

#include <runtime/filesystem/devices/host_path_entry.h>

RTCVAR_DEFINE_BOOL(allow_game_relative_writes, false, "Filesystem",
                    "Not useful to non-developers. Allows code to write to paths "
                    "relative to game://. Used for "
                    "generating test data to compare with original hardware.");

RTCVAR_DEFINE_INT32(filesystem_debug_log_fe_asset_ops_remaining, 0, "Filesystem",
                     "Log FE/import-skater-related file opens and reads for this many operations")
    .range(0, 10000)
    .lifecycle(runtime::cvar::Lifecycle::kHotReload)
    .debug_only();

RTCVAR_DEFINE_INT32(filesystem_debug_log_team_profile_background_remaining, 0, "Filesystem",
                     "Log team_profile_background_0.rx2 file opens and reads for this many "
                     "operations")
    .range(0, 10000)
    .lifecycle(runtime::cvar::Lifecycle::kHotReload)
    .debug_only();

namespace runtime::filesystem {

namespace {

bool LooksLikeSkaterPreviewAssetPath(std::string_view path) {
  std::string lower(path);
  std::transform(lower.begin(), lower.end(), lower.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  static constexpr std::string_view kNeedles[] = {
      "import_skater",    "team_management", "preset",          "skater",
      "preview",          "fedynamic",       "fedata",          "fetexture",
      "createacharacter", "db.big",          "data/fe",         "data\\fe",
  };
  for (std::string_view needle : kNeedles) {
    if (lower.find(needle) != std::string::npos) {
      return true;
    }
  }
  return false;
}

bool LooksLikeTeamProfileBackgroundPath(std::string_view path) {
  std::string lower(path);
  std::transform(lower.begin(), lower.end(), lower.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return lower.find("team_profile_background_0") != std::string::npos;
}

bool ConsumeFeAssetLogBudget() {
  const int32_t remaining = RTCVAR_GET(filesystem_debug_log_fe_asset_ops_remaining);
  if (remaining <= 0) {
    return false;
  }
  RTCVAR_SET(filesystem_debug_log_fe_asset_ops_remaining, remaining - 1);
  return true;
}

bool ConsumeTeamProfileBackgroundLogBudget() {
  const int32_t remaining = RTCVAR_GET(filesystem_debug_log_team_profile_background_remaining);
  if (remaining <= 0) {
    return false;
  }
  RTCVAR_SET(filesystem_debug_log_team_profile_background_remaining, remaining - 1);
  return true;
}

}  // namespace

VirtualFileSystem::VirtualFileSystem() {}

VirtualFileSystem::~VirtualFileSystem() {
  // Delete all devices.
  // This will explode if anyone is still using data from them.
  devices_.clear();
  symlinks_.clear();
}

bool VirtualFileSystem::RegisterDevice(std::unique_ptr<Device> device) {
  auto global_lock = global_critical_region_.Acquire();
  devices_.emplace_back(std::move(device));
  return true;
}

void VirtualFileSystem::DumpState() {
  auto global_lock = global_critical_region_.Acquire();
  for (const auto& d : devices_) {
    RTFS_INFO("VFS device : '{}'", d->mount_path());
  }
  for (const auto& s : symlinks_) {
    RTFS_INFO("VFS symlink : '{}' -> '{}'", s.first, s.second);
  }
}

bool VirtualFileSystem::UnregisterDevice(const std::string_view path) {
  return DetachDevice(path) != nullptr;
}

std::unique_ptr<Device> VirtualFileSystem::DetachDevice(const std::string_view path) {
  auto global_lock = global_critical_region_.Acquire();
  for (auto it = devices_.begin(); it != devices_.end(); ++it) {
    if ((*it)->mount_path() == path) {
      RTFS_DEBUG("Unregistered device: {}", (*it)->mount_path());
      auto device = std::move(*it);
      devices_.erase(it);
      return device;
    }
  }
  return nullptr;
}

bool VirtualFileSystem::RegisterSymbolicLink(const std::string_view path,
                                             const std::string_view target) {
  auto global_lock = global_critical_region_.Acquire();
  symlinks_.insert({std::string(path), std::string(target)});
  RTFS_DEBUG("Registered symbolic link: {} => {}", path, target);

  return true;
}

bool VirtualFileSystem::UnregisterSymbolicLink(const std::string_view path) {
  auto global_lock = global_critical_region_.Acquire();
  auto it = std::find_if(symlinks_.cbegin(), symlinks_.cend(), [&](const auto& s) {
    return runtime::string::utf8_equal_case(path, s.first);
  });
  if (it == symlinks_.end()) {
    return false;
  }
  RTFS_DEBUG("Unregistered symbolic link: {} => {}", it->first, it->second);

  symlinks_.erase(it);
  return true;
}

bool VirtualFileSystem::FindSymbolicLink(const std::string_view path, std::string& target) {
  // Sous verrou : un montage de paquet sur un autre fil modifie symlinks_ pendant le parcours.
  auto global_lock = global_critical_region_.Acquire();
  // Correspondance SENSIBLE a la casse : les liens de noms ne différant que par la casse (ex.
  // « game: » monte par l'hote et « GAME: » pose par XAM pour le lecteur de disque) sont deux
  // volumes DISTINCTS. En insensible, le choix entre les deux est arbitraire (ordre de la map) :
  // les chargements de modules tombaient tantot sur le volume du titre, tantot sur le lecteur
  // vide (mesure du 2026-11-21, docs/xam_recompile.md).
  auto it = std::find_if(symlinks_.cbegin(), symlinks_.cend(), [&](const auto& s) {
    return runtime::string::utf8_starts_with(path, s.first);
  });
  if (it == symlinks_.cend()) {
    return false;
  }
  target = (*it).second;
  return true;
}

bool VirtualFileSystem::ResolveSymbolicLink(const std::string_view path, std::string& result) {
  result = path;
  bool was_resolved = false;
  while (true) {
    auto it = std::find_if(symlinks_.cbegin(), symlinks_.cend(), [&](const auto& s) {
      return runtime::string::utf8_starts_with(result, s.first);
    });
    if (it == symlinks_.cend()) {
      break;
    }
    // Found symlink!
    auto target_path = (*it).second;
    auto relative_path = result.substr((*it).first.size());
    result = target_path + relative_path;
    was_resolved = true;
  }
  return was_resolved;
}

Entry* VirtualFileSystem::ResolvePath(const std::string_view path) {
  auto global_lock = global_critical_region_.Acquire();

  // Resolve relative paths
  auto normalized_path(runtime::string::utf8_canonicalize_guest_path(path));

  // Resolve symlinks.
  std::string resolved_path;
  bool had_symlink = ResolveSymbolicLink(normalized_path, resolved_path);
  const std::string pre_symlink_path = normalized_path;
  if (had_symlink) {
    normalized_path = resolved_path;
  }

  // Find the device.
  auto it = std::find_if(devices_.cbegin(), devices_.cend(), [&](const auto& d) {
    return runtime::string::utf8_starts_with_case(normalized_path, d->mount_path());
  });
  if (it == devices_.cend() && had_symlink && normalized_path != pre_symlink_path) {
    // Lien symbolique pendant : sa cible a ete desenregistree (paquet de contenu ferme, etc.).
    // Retenter avec le chemin d'origine avant d'echouer — sinon un montage legitime sur le meme
    // prefixe devient invisible des qu'un lien du meme nom pointe vers un peripherique mort.
    RTFS_WARN("VFS: '{}' -> cible de lien symbolique sans peripherique ({}), essai du chemin d'origine",
               path, normalized_path);
    normalized_path = pre_symlink_path;
    it = std::find_if(devices_.cbegin(), devices_.cend(), [&](const auto& d) {
      return runtime::string::utf8_starts_with_case(normalized_path, d->mount_path());
    });
  }
  if (it == devices_.cend()) {
    // Périphérique absent : résultat normal pour l'invité (l'appelant reçoit « chemin introuvable »), que XAM et le
    // Dashboard provoquent par conception : sondage de \Device\UpdateStorage0..15 et de \Device\Mass0 à la recherche de
    // mises à jour, DASHUSER: (profil monté par XamProfileOpen) tant qu'aucun profil n'est connecté, modules optionnels...
    // Un avertissement par famille de périphériques (nom sans ses chiffres finaux), les accès suivants en debug.
    std::string family = normalized_path;
    if (runtime::string::utf8_starts_with_case(family, "\\Device\\")) {
      const size_t end = family.find('\\', 8);
      family = family.substr(0, end);
    } else if (const size_t colon = family.find(':'); colon != std::string::npos) {
      family = family.substr(0, colon + 1);
    } else {
      family = "(chemin relatif)";
    }
    while (!family.empty() && family.back() >= '0' && family.back() <= '9') family.pop_back();
    static std::mutex missing_mutex;
    static std::vector<std::string> missing_families;
    bool first = false;
    {
      std::lock_guard lock(missing_mutex);
      if (std::find(missing_families.begin(), missing_families.end(), family) == missing_families.end()) {
        missing_families.push_back(family);
        first = true;
      }
    }
    if (first) {
      RTFS_INFO("VFS: '{}' -> aucun périphérique (famille « {} » ; accès suivants en debug)", path, family);
    } else {
      RTFS_DEBUG("VFS: '{}' -> aucun périphérique", path);
    }
    return nullptr;
  }

  const auto& device = *it;
  auto relative_path = normalized_path.substr(device->mount_path().size());
  auto* entry = device->ResolvePath(relative_path);

  if (entry) {
    if (had_symlink) {
      RTFS_TRACE("VFS resolved '{}' via symlink '{}' on device '{}' -> '{}'", path,
                  normalized_path, device->mount_path(), entry->absolute_path());
    } else {
      RTFS_TRACE("VFS resolved '{}' on device '{}' -> '{}'", path, device->mount_path(),
                  entry->absolute_path());
    }
  } else {
    if (had_symlink) {
      RTFS_DEBUG("VFS: entry not found for '{}' (via symlink '{}') on device '{}'", path,
                  normalized_path, device->mount_path());
    } else {
      RTFS_DEBUG("VFS: entry not found for '{}' on device '{}'", path, device->mount_path());
    }
  }

  return entry;
}

Entry* VirtualFileSystem::CreatePath(const std::string_view path, uint32_t attributes) {
  auto global_lock = global_critical_region_.Acquire();
  // Create all required directories recursively.
  auto path_parts = runtime::string::utf8_split_path(path);
  if (path_parts.empty()) {
    return nullptr;
  }
  auto partial_path = std::string(path_parts[0]);
  auto partial_entry = ResolvePath(partial_path);
  if (!partial_entry) {
    return nullptr;
  }
  auto parent_entry = partial_entry;
  for (size_t i = 1; i < path_parts.size() - 1; ++i) {
    partial_path = runtime::string::utf8_join_guest_paths(partial_path, path_parts[i]);
    auto child_entry = ResolvePath(partial_path);
    if (!child_entry) {
      child_entry = parent_entry->CreateEntry(path_parts[i], kFileAttributeDirectory);
    }
    if (!child_entry) {
      return nullptr;
    }
    parent_entry = child_entry;
  }
  return parent_entry->CreateEntry(path_parts[path_parts.size() - 1], attributes);
}

bool VirtualFileSystem::DeletePath(const std::string_view path) {
  auto global_lock = global_critical_region_.Acquire();
  auto entry = ResolvePath(path);
  if (!entry) {
    return false;
  }
  auto parent = entry->parent();
  if (!parent) {
    // Can't delete root.
    return false;
  }
  const std::string deleted = entry->absolute_path();
  if (!parent->Delete(entry)) {
    return false;
  }
  Entry::NotifyDeleted(deleted);
  return true;
}

X_STATUS VirtualFileSystem::RenameEntry(Entry* entry, Entry* root_entry, const std::string_view path,
                                       bool replace_existing) {
  auto global_lock = global_critical_region_.Acquire();
  const auto base_path = runtime::string::utf8_find_base_guest_path(path);
  const auto name = runtime::string::utf8_find_name_from_guest_path(path);
  if (name.empty()) {
    return X_STATUS_OBJECT_NAME_INVALID;
  }
  Entry* parent = base_path.empty() ? (root_entry ? root_entry : entry->parent())
                  : root_entry      ? root_entry->ResolvePath(base_path)
                                    : ResolvePath(base_path);
  if (!parent) {
    return X_STATUS_OBJECT_PATH_NOT_FOUND;
  }
  if (!root_entry && !base_path.empty()) {
    ResolvePath(path);  // a target that is on the host but was never asked for becomes a child of parent
  }
  return entry->MoveTo(parent, name, replace_existing);
}

X_STATUS VirtualFileSystem::OpenFile(Entry* root_entry, const std::string_view path,
                                     FileDisposition creation_disposition, uint32_t desired_access,
                                     bool is_directory, bool is_non_directory, File** out_file,
                                     FileAction* out_action) {
  // An entry found stays valid only under this lock, until the file opened holds it (File).
  auto global_lock = global_critical_region_.Acquire();

  // TODO(gibbed): should 'is_directory' remain as a bool or should it be
  // flipped to a generic FileAttributeFlags?

  // Cleanup access.
  if (desired_access & FileAccess::kGenericRead) {
    desired_access |= FileAccess::kFileReadData;
  }
  if (desired_access & FileAccess::kGenericWrite) {
    desired_access |= FileAccess::kFileWriteData;
  }
  if (desired_access & FileAccess::kGenericAll) {
    desired_access |= FileAccess::kFileReadData | FileAccess::kFileWriteData;
  }

  // Lookup host device/parent path.
  // If no device or parent, fail.
  Entry* parent_entry = nullptr;
  Entry* entry = nullptr;

  auto base_path = runtime::string::utf8_find_base_guest_path(path);
  if (!base_path.empty()) {
    parent_entry = !root_entry ? ResolvePath(base_path) : root_entry->ResolvePath(base_path);
    if (!parent_entry && !root_entry) {
      // Racine d'un périphérique (« \Device\Mass0\ », ouverte comme répertoire par XAM pour énumérer un support USB) : son parent
      // (« \Device ») n'est pas une entrée du VFS ; la racine elle-même se résout directement.
      entry = ResolvePath(path);
      if (entry && (entry->attributes() & kFileAttributeDirectory)) {
        parent_entry = nullptr;
      } else {
        entry = nullptr;
      }
    }
    if (!parent_entry && !entry) {
      *out_action = FileAction::kDoesNotExist;
      return X_STATUS_NO_SUCH_FILE;
    }

    auto file_name = runtime::string::utf8_find_name_from_guest_path(path);
    if (parent_entry) entry = parent_entry->GetChild(file_name);
    if (!entry && !root_entry) {
      // Some virtual overlays are registered for a full path that doesn't exist
      // under the real parent device. Resolve the full path too so those
      // symlinks can satisfy opens like d:\data\scene\.
      entry = ResolvePath(path);
      if (entry) {
        parent_entry = entry->parent();
      }
    }
  } else {
    entry = !root_entry ? ResolvePath(path) : root_entry->GetChild(path);
  }

  if (entry) {
    if (entry->attributes() & kFileAttributeDirectory && is_non_directory) {
      return X_STATUS_FILE_IS_A_DIRECTORY;
    }

    // If the cached entry does not exist on host anymore, invalidate it.
    if (parent_entry) {
      const auto* host_path_entry = dynamic_cast<const HostPathEntry*>(parent_entry);
      if (host_path_entry) {
        const auto file_path = host_path_entry->host_path() / runtime::to_path(entry->name());
        if (!std::filesystem::exists(file_path)) {
          entry->Delete();
          entry = nullptr;
        }
      }
    }
    if (entry && entry->delete_on_close()) {
      return X_STATUS_DELETE_PENDING;  // goes away with the last file that is open on it
    }
  }

  // Check if exists (if we need it to), or that it doesn't (if it shouldn't).
  switch (creation_disposition) {
    case FileDisposition::kOpen:
    case FileDisposition::kOverwrite:
      // Must exist.
      if (!entry) {
        *out_action = FileAction::kDoesNotExist;
        return X_STATUS_NO_SUCH_FILE;
      }
      break;
    case FileDisposition::kCreate:
      // Must not exist.
      if (entry) {
        *out_action = FileAction::kExists;
        return X_STATUS_OBJECT_NAME_COLLISION;
      }
      break;
    default:
      // Either way, ok.
      break;
  }

  // Verify permissions.
  bool wants_write =
      desired_access & FileAccess::kFileWriteData || desired_access & FileAccess::kFileAppendData;
  if (wants_write &&
      ((parent_entry && parent_entry->is_read_only()) || (entry && entry->is_read_only()))) {
    // Match Xenia behavior: downgrade to read access instead of failing.
    RTFS_DEBUG("Attempted to open read-only file/dir for write: {}", path);
    desired_access = FileAccess::kGenericRead | FileAccess::kFileReadData;
  }

  if (!entry) {
    *out_action = FileAction::kCreated;
  } else {
    // Replacing a directory is refused (the fallback below would delete its whole tree).
    if ((entry->attributes() & kFileAttributeDirectory) && creation_disposition != FileDisposition::kOpen &&
        creation_disposition != FileDisposition::kOpenIf) {
      *out_action = FileAction::kExists;
      return X_STATUS_OBJECT_NAME_COLLISION;
    }
    // May need to delete, if it exists.
    switch (creation_disposition) {
      case FileDisposition::kCreate:
        // Shouldn't be possible to hit this.
        assert_always();
        return X_STATUS_ACCESS_DENIED;
      case FileDisposition::kSuperscede:
        if (!entry->Truncate()) {
          if (!entry->Delete()) {
            return X_STATUS_ACCESS_DENIED;
          }
          entry = nullptr;
        }
        *out_action = FileAction::kSuperseded;
        break;
      case FileDisposition::kOpen:
      case FileDisposition::kOpenIf:
        // Normal open.
        *out_action = FileAction::kOpened;
        break;
      case FileDisposition::kOverwrite:
      case FileDisposition::kOverwriteIf:
        if (!entry->Truncate()) {
          if (!entry->Delete()) {
            return X_STATUS_ACCESS_DENIED;
          }
          entry = nullptr;
        }
        *out_action = FileAction::kOverwritten;
        break;
    }
  }
  if (!entry) {
    // Create if needed (either new or as a replacement).
    const uint32_t new_attributes = !is_directory ? kFileAttributeNormal : kFileAttributeDirectory;
    // Parent already resolved above : create the entry directly under it. CreatePath() splits the path and resolves its first
    // component alone, which fails for absolute device paths ("\Device\Harddisk0\Partition1\...", no device named "Device").
    if (parent_entry) {
      entry = parent_entry->CreateEntry(runtime::string::utf8_find_name_from_guest_path(path), new_attributes);
    } else {
      entry = CreatePath(path, new_attributes);
    }
    if (!entry) {
      return X_STATUS_ACCESS_DENIED;
    }
  }

  // Open.
  auto result = entry->Open(desired_access, out_file);
  if (LooksLikeTeamProfileBackgroundPath(path) && ConsumeTeamProfileBackgroundLogBudget()) {
    RTFS_WARN(
        "Team profile BG diagnostic: op=open, path='{}', access={:#x}, disposition={}, action={}, "
        "status={:#x}, entry='{}'",
        path, desired_access, static_cast<int>(creation_disposition), static_cast<int>(*out_action),
        result, entry ? entry->absolute_path() : std::string_view("<null>"));
  }
  if (LooksLikeSkaterPreviewAssetPath(path) && ConsumeFeAssetLogBudget()) {
    RTFS_WARN(
        "FE asset diagnostic: op=open, path='{}', access={:#x}, disposition={}, action={}, "
        "status={:#x}, entry='{}'",
        path, desired_access, static_cast<int>(creation_disposition), static_cast<int>(*out_action),
        result, entry ? entry->absolute_path() : std::string_view("<null>"));
  }
  if (XFAILED(result)) {
    *out_action = FileAction::kDoesNotExist;
  } else if (*out_action == FileAction::kCreated) {
    (*out_file)->set_created();
  }
  return result;
}

}  // namespace runtime::filesystem
