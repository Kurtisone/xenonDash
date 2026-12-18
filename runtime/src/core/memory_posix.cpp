/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2020 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 *
 * @modified    Tom Clay & Rien Gupta, 2026 - Adapted for Runtime runtime (POSIX + macOS)
 */

#include <atomic>
#include <cerrno>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <functional>
#include <string>

#include <fcntl.h>


#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <runtime/logging.h>
#include <runtime/math.h>
#include <runtime/memory/utils.h>
#include <runtime/platform.h>
#include <runtime/string.h>

// macOS off_t is 64-bit with no *64 large-file variants; Linux keeps the
// explicit *64 forms for legacy 32-bit off_t distributions.
#define rt_mmap64 mmap64
#define rt_ftruncate64 ftruncate64

#include <linux/fs.h>  // PROCMAP_QUERY (Linux 6.11+)
#ifndef PROCMAP_QUERY
// Older kernel headers (the Steam Deck build container): the ABI is stable and
// the kernel answers ENOTTY when it lacks the ioctl, so what decides is the
// running kernel, not the one built against.
#define PROCMAP_QUERY _IOWR('f', 17, struct procmap_query)
enum {
  PROCMAP_QUERY_VMA_READABLE = 0x01,
  PROCMAP_QUERY_VMA_WRITABLE = 0x02,
  PROCMAP_QUERY_VMA_EXECUTABLE = 0x04,
  PROCMAP_QUERY_VMA_SHARED = 0x08,
};
struct procmap_query {
  uint64_t size;
  uint64_t query_flags;
  uint64_t query_addr;
  uint64_t vma_start;
  uint64_t vma_end;
  uint64_t vma_flags;
  uint64_t vma_page_size;
  uint64_t vma_offset;
  uint64_t inode;
  uint32_t dev_major;
  uint32_t dev_minor;
  uint32_t vma_name_size;
  uint32_t build_id_size;
  uint64_t vma_name_addr;
  uint64_t build_id_addr;
};
#endif
#include <sys/ioctl.h>


namespace runtime {
namespace memory {

// Convert a filesystem path to a valid shm_open name (must start with /, no other slashes).
// macOS enforces a 31-character total limit, so long names are folded from the full path rather
// than only the filename. This keeps equal filenames in different directories distinct.
static std::string MakeShmName(const std::filesystem::path& path) {
  std::string name = path.string();
  for (char& c : name) {
    if (c == '/') {
      c = '_';
    }
  }
  if (name.empty() || name[0] != '/') {
    name.insert(name.begin(), '/');
  }
  return name;
}


size_t page_size() {
  return getpagesize();
}
size_t allocation_granularity() {
  return page_size();
}

uint32_t ToPosixProtectFlags(PageAccess access) {
  switch (access) {
    case PageAccess::kNoAccess:
      return PROT_NONE;
    case PageAccess::kReadOnly:
      return PROT_READ;
    case PageAccess::kReadWrite:
      return PROT_READ | PROT_WRITE;
    case PageAccess::kExecuteReadOnly:
      // Statically recompiled guest code executes from the host image, never
      // from guest pages, so execute requests are served without PROT_EXEC.
      // This keeps the process W^X: no path through this layer can create
      // executable memory.
      return PROT_READ;
    case PageAccess::kExecuteReadWrite:
      return PROT_READ | PROT_WRITE;
    default:
      assert_unhandled_case(access);
      return PROT_NONE;
  }
}

bool IsWritableExecutableMemorySupported() {
  return true;
}

// TODO(tomc): this needs to go somewhere else. we should utilize the platform namespace more.
namespace {

struct LinuxMapEntry {
  uintptr_t start = 0;
  uintptr_t end = 0;
  char perms[5] = {};
};

// Parse a line from /proc/self/maps into a LinuxMapEntry
static bool ParseProcMapsLine(const std::string& line, LinuxMapEntry& out) {
  out = LinuxMapEntry{};
  unsigned long long start = 0, end = 0;
  char perms[5] = {};
  const int matched = std::sscanf(line.c_str(), "%llx-%llx %4s", &start, &end, perms);
  if (matched < 3)
    return false;
  out.start = static_cast<uintptr_t>(start);
  out.end = static_cast<uintptr_t>(end);
  std::memcpy(out.perms, perms, sizeof(out.perms));
  return out.start < out.end;
}

#ifdef PROCMAP_QUERY
// Looks up the mapping containing the address with the PROCMAP_QUERY ioctl
// (Linux 6.11+): one lookup rather than reading and parsing all of
// /proc/self/maps, which has thousands of lines once guest memory is watched
// page by page, and which the access violation handler queries on every write
// watch fault while holding the global critical region. Returns 1 if found, 0 if
// the address is not mapped, -1 if the kernel lacks the ioctl.
static int QueryMapEntry(uintptr_t addr, LinuxMapEntry& out_entry) {
  static std::atomic<bool> unsupported{false};
  if (unsupported.load(std::memory_order_relaxed)) {
    return -1;
  }
  // One descriptor per thread: concurrent queries never share one.
  struct MapsFile {
    int fd = open("/proc/self/maps", O_RDONLY | O_CLOEXEC);
    ~MapsFile() {
      if (fd >= 0) {
        close(fd);
      }
    }
  };
  thread_local MapsFile maps;
  if (maps.fd < 0) {
    return -1;
  }
  procmap_query query = {};
  query.size = sizeof(query);
  query.query_addr = addr;
  if (ioctl(maps.fd, PROCMAP_QUERY, &query) != 0) {
    if (errno == ENOENT) {
      return 0;
    }
    if (errno == ENOTTY) {
      unsupported.store(true, std::memory_order_relaxed);
    }
    return -1;
  }
  out_entry = LinuxMapEntry{};
  out_entry.start = uintptr_t(query.vma_start);
  out_entry.end = uintptr_t(query.vma_end);
  out_entry.perms[0] = (query.vma_flags & PROCMAP_QUERY_VMA_READABLE) ? 'r' : '-';
  out_entry.perms[1] = (query.vma_flags & PROCMAP_QUERY_VMA_WRITABLE) ? 'w' : '-';
  out_entry.perms[2] = (query.vma_flags & PROCMAP_QUERY_VMA_EXECUTABLE) ? 'x' : '-';
  out_entry.perms[3] = (query.vma_flags & PROCMAP_QUERY_VMA_SHARED) ? 's' : 'p';
  return 1;
}
#endif  // PROCMAP_QUERY

// Find the mapping entry in /proc/self/maps that contains the given address
static bool FindEntryForAddress(void* address, LinuxMapEntry& out_entry) {
  const uintptr_t addr = reinterpret_cast<uintptr_t>(address);
#ifdef PROCMAP_QUERY
  int queried = QueryMapEntry(addr, out_entry);
  if (queried >= 0) {
    return queried != 0;
  }
#endif  // PROCMAP_QUERY
  std::ifstream maps("/proc/self/maps");
  if (!maps.is_open())
    return false;
  std::string line;
  while (std::getline(maps, line)) {
    LinuxMapEntry e;
    if (!ParseProcMapsLine(line, e))
      continue;
    if (addr >= e.start && addr < e.end) {
      out_entry = e;
      return true;
    }
  }
  return false;
}

// Check if [base, base+length) is fully covered by existing mappings (no gaps)
static bool IsRangeFullyMapped(void* base_address, size_t length) {
  if (!base_address || length == 0)
    return false;

  const uintptr_t begin = reinterpret_cast<uintptr_t>(base_address);
  const uintptr_t end = begin + length;
  if (end < begin) {  // overflow check
    return false;
  }

  std::ifstream maps("/proc/self/maps");
  if (!maps.is_open())
    return false;

  uintptr_t cursor = begin;
  std::string line;
  while (std::getline(maps, line)) {
    LinuxMapEntry e;
    if (!ParseProcMapsLine(line, e))
      continue;
    if (e.end <= cursor)
      continue;
    if (e.start > cursor)
      return false;  // gap found
    cursor = e.end;
    if (cursor >= end)
      return true;
  }
  return cursor >= end;
}

// Convert /proc/self/maps permission chars to PageAccess
static PageAccess PermsToPageAccess(const char perms[5]) {
  const bool r = perms[0] == 'r';
  const bool w = perms[1] == 'w';
  const bool x = perms[2] == 'x';

  if (!r && !w && !x)
    return PageAccess::kNoAccess;
  if (x)
    return w ? PageAccess::kExecuteReadWrite : PageAccess::kExecuteReadOnly;
  return w ? PageAccess::kReadWrite : PageAccess::kReadOnly;
}

}  // namespace

void* AllocFixed(void* base_address, size_t length, AllocationType allocation_type,
                 PageAccess access) {
  // Emulates Windows VirtualAlloc behavior:
  // - Reserve: create PROT_NONE mapping to hold address space
  // - Commit on existing reservation: mprotect to enable access (EEXIST path)
  // - New allocation: mmap with MAP_FIXED_NOREPLACE (never silently replace)
  const uint32_t prot_requested = ToPosixProtectFlags(access);

  // Determine initial protection based on allocation type
  int prot_initial = 0;
  switch (allocation_type) {
    case AllocationType::kReserve:
      prot_initial = PROT_NONE;
      break;
    case AllocationType::kCommit:
    case AllocationType::kReserveCommit:
    default:
      prot_initial = static_cast<int>(prot_requested);
      break;
  }

    // On macOS, MAP_FIXED_NOREPLACE is unavailable. kCommit on a pre-reserved
    // range uses mprotect to avoid clobbering the existing reservation. Do not
    // widen sub-host-page requests here - higher-level guest heaps must reconcile
    // all guest permissions sharing a host page first.

  int flags = MAP_PRIVATE | MAP_ANONYMOUS;
#if defined(MAP_FIXED_NOREPLACE)
  if (base_address) {
    flags |= MAP_FIXED_NOREPLACE;
  }
#else
  if (base_address) {
    flags |= MAP_FIXED;
  }
#endif

  void* result = mmap(base_address, length, prot_initial, flags, -1, 0);
  if (result != MAP_FAILED) {
    return result;
  }
#if defined(MAP_FIXED_NOREPLACE) && RT_PLATFORM_LINUX
  // Handle EEXIST: address already has a mapping (e.g., from prior Reserve)
  // This is the "commit on existing reservation" path
  if (errno == EEXIST && base_address &&
      (allocation_type == AllocationType::kCommit ||
       allocation_type == AllocationType::kReserveCommit)) {
    // Verify the entire range is mapped before using mprotect
    if (IsRangeFullyMapped(base_address, length)) {
      if (mprotect(base_address, length, static_cast<int>(prot_requested)) == 0) {
        return base_address;
      }
    }
  }
#endif

  return nullptr;
}

bool DeallocFixed(void* base_address, size_t length, DeallocationType deallocation_type) {
  switch (deallocation_type) {
    case DeallocationType::kDecommit: {
      // Decommit: remove access first, then release physical pages
      if (mprotect(base_address, length, PROT_NONE) != 0) {
        return false;
      }
#if defined(MADV_DONTNEED)
      (void)madvise(base_address, length, MADV_DONTNEED);
#endif
      return true;
    }
    case DeallocationType::kRelease: {
      return munmap(base_address, length) == 0;
    }
    default:
      // how we get here? :(
      assert_always();
      return false;
  }
}

void PunchHole(void* base_address, size_t length) {
#if RT_PLATFORM_LINUX && defined(MADV_REMOVE)
  // MADV_DONTNEED ne libère rien sur un mapping MAP_SHARED de memfd : les pages restent dans le
  // fichier. MADV_REMOVE les retire (et tous les miroirs du même décalage, voulu : bloc libéré).
  // Exige un mapping inscriptible.
  if (madvise(base_address, length, MADV_REMOVE) == 0) return;
  if (errno == EACCES && mprotect(base_address, length, PROT_READ | PROT_WRITE) == 0) {
    (void)madvise(base_address, length, MADV_REMOVE);
  }
#else
  (void)base_address;
  (void)length;
#endif
}

bool Protect(void* base_address, size_t length, PageAccess access, PageAccess* out_old_access) {
  if (out_old_access) {
    *out_old_access = PageAccess::kNoAccess;
  }

  // NOTE(tomc): we may want to look at doing this differently. it should work for now
  //             but there is a TOCTOU window between reading and changing.
  //             This really shouldn't be an issue since VirtualProtect on Windows isn't truly
  //             atomic in a mutli-threaded process either, but it's something to be aware of.
  // Query old access before changing, if the caller needs it
  if (out_old_access) {
    LinuxMapEntry e;
    if (FindEntryForAddress(base_address, e)) {
      *out_old_access = PermsToPageAccess(e.perms);
    }
  }

  uint32_t prot = ToPosixProtectFlags(access);
  int ret = mprotect(base_address, length, prot);
  if (ret != 0) {
    RTSYS_ERROR("mprotect({}, 0x{:X}, {}) failed: {} ({})", base_address, length, prot,
                 strerror(errno), errno);
  }
  return ret == 0;
}

bool QueryProtect(void* base_address, size_t& length, PageAccess& access_out) {
  access_out = PageAccess::kNoAccess;
  length = 0;

  LinuxMapEntry e;
  if (!FindEntryForAddress(base_address, e)) {
    return false;
  }

  const uintptr_t addr = reinterpret_cast<uintptr_t>(base_address);
  length = static_cast<size_t>(e.end - addr);
  access_out = PermsToPageAccess(e.perms);

  return true;
}

FileMappingHandle CreateFileMappingHandle(const std::filesystem::path& path, size_t length,
                                          PageAccess access, bool commit) {
  int oflag;
  switch (access) {
    case PageAccess::kNoAccess:
      oflag = 0;
      break;
    case PageAccess::kReadOnly:
    case PageAccess::kExecuteReadOnly:
      oflag = O_RDONLY;
      break;
    case PageAccess::kReadWrite:
    case PageAccess::kExecuteReadWrite:
      oflag = O_RDWR;
      break;
    default:
      assert_always();
      return kFileMappingHandleInvalid;
  }
  // memfd_create d'abord : c'est un fichier anonyme adosse a la memoire, sans passer par tmpfs.
  // Avec shm_open, le fichier vit dans /dev/shm, dont la taille par defaut (souvent 64 Mo dans un
  // conteneur, parfois moins sur une distribution configuree serre) est tres inferieure aux 4,5 Go
  // de l'arene invitee. ftruncate reussit alors sur un tmpfs non rempli, mais toute ecriture dans
  // les pages non stockables leve SIGBUS en pleine execution : le symptome est une tempete de
  // fautes d'ecriture et un ecran noir, sans aucun message. memfd n'a pas cette limite, la
  // memoire etant allouee a la demande par le noyau.
  auto full_path = MakeShmName(path);
  int ret = -1;
#if defined(__linux__) && defined(MFD_CLOEXEC)
  ret = memfd_create(full_path.c_str(), MFD_CLOEXEC);
#endif
  if (ret < 0) {
    oflag |= O_CREAT;
    ret = shm_open(full_path.c_str(), oflag, 0777);
    if (ret < 0) {
      RTSYS_ERROR("CreateFileMappingHandle: shm_open a echoue pour 0x{:X} octets : {}", length,
                   std::strerror(errno));
      return kFileMappingHandleInvalid;
    }
  }
  if (rt_ftruncate64(ret, static_cast<off_t>(length)) != 0) {
    const int err = errno;
    close(ret);
    shm_unlink(full_path.c_str());
    RTSYS_ERROR(
        "CreateFileMappingHandle: impossible de dimensionner la memoire invitee a 0x{:X} octets "
        "({}) : la memoire de l'invite ne pourra pas etre ecrite (SIGBUS en execution). "
        "Elargir /dev/shm ou autoriser memfd_create.",
        length, std::strerror(err));
    return kFileMappingHandleInvalid;
  }
  // Nothing reopens the object by name: unlink it now so the descriptor alone
  // keeps it alive. Otherwise a crash or kill leaves the whole guest memory
  // file (4.5 GB) in /dev/shm until reboot, and once tmpfs fills up the next
  // launch stalls with a black screen.
  shm_unlink(full_path.c_str());
  return static_cast<FileMappingHandle>(ret);
}

void CloseFileMappingHandle(FileMappingHandle handle, const std::filesystem::path& path) {
  close(static_cast<int>(handle));
  auto full_path = MakeShmName(path);
  shm_unlink(full_path.c_str());
}

void* MapFileView(FileMappingHandle handle, void* base_address, size_t length, PageAccess access,
                  size_t file_offset) {
  // file_offset must be page-aligned
  const size_t page = page_size();
  if (file_offset % page != 0) {
    return nullptr;
  }

  int flags = MAP_SHARED;

  // For file views, we need MAP_FIXED to replace existing reservations.
  // The emulator reserves address space first, then maps file views into it.
  // MAP_FIXED_NOREPLACE would fail with EEXIST in this case.
  if (base_address) {
    flags |= MAP_FIXED;
  }

  uint32_t prot = ToPosixProtectFlags(access);
  void* result = rt_mmap64(base_address, length, prot, flags, static_cast<int>(handle),
                            static_cast<off_t>(file_offset));
  if (result == MAP_FAILED) {
    return nullptr;
  }

  // Verify we got the address we asked for
  if (base_address && result != base_address) {
    munmap(result, length);
    return nullptr;
  }

  return result;
}

bool UnmapFileView(FileMappingHandle handle, void* base_address, size_t length) {
  return munmap(base_address, length) == 0;
}

}  // namespace memory
}  // namespace runtime
