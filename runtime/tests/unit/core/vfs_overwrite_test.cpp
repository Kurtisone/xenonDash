#include <unistd.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include <runtime/filesystem.h>
#include <runtime/filesystem/devices/host_path_device.h>
#include <runtime/filesystem/entry.h>
#include <runtime/filesystem/file.h>
#include <runtime/filesystem/vfs.h>

using runtime::X_STATUS;
using runtime::filesystem::FileAccess;
using runtime::filesystem::FileAction;
using runtime::filesystem::FileDisposition;
using runtime::filesystem::HostPathDevice;
using runtime::filesystem::VirtualFileSystem;

namespace {

constexpr std::string_view kMountPath = "\\TestStore";
constexpr std::string_view kSymlink = "test:";
constexpr std::string_view kGuestPath = "test:\\savegame.dat";
constexpr std::string_view kOriginal = "AAAA";

class ScopedStore {
 public:
  ScopedStore() {
    root_ = std::filesystem::temp_directory_path() /
            ("runtime_vfs_overwrite_" + std::to_string(getpid()) + "_" + std::to_string(counter_++));  // ctest : cas en parallèle, 1 processus chacun
    std::error_code ec;
    std::filesystem::remove_all(root_, ec);
    std::filesystem::create_directories(root_, ec);

    FILE* file = runtime::filesystem::OpenFile(host_path(), "wb");
    REQUIRE(file != nullptr);
    fwrite(kOriginal.data(), 1, kOriginal.size(), file);
    fclose(file);

    auto device = std::make_unique<HostPathDevice>(kMountPath, root_, false, true);
    REQUIRE(device->Initialize());
    REQUIRE(vfs_.RegisterDevice(std::move(device)));
    REQUIRE(vfs_.RegisterSymbolicLink(kSymlink, kMountPath));
  }

  ~ScopedStore() {
    std::error_code ec;
    std::filesystem::remove_all(root_, ec);
  }

  VirtualFileSystem& vfs() { return vfs_; }

  std::filesystem::path host_path() const { return root_ / "savegame.dat"; }
  const std::filesystem::path& root() const { return root_; }

  void write(const std::filesystem::path& name, std::string_view text) const {
    std::filesystem::create_directories((root_ / name).parent_path());
    FILE* file = runtime::filesystem::OpenFile(root_ / name, "wb");
    REQUIRE(file != nullptr);
    fwrite(text.data(), 1, text.size(), file);
    fclose(file);
  }

  runtime::filesystem::File* open(std::string_view path) {
    runtime::filesystem::File* file = nullptr;
    FileAction action = FileAction::kDoesNotExist;
    vfs_.OpenFile(nullptr, path, FileDisposition::kOpen, FileAccess::kGenericRead, false, false, &file, &action);
    return file;
  }

  // Names a directory listing gives, as NtQueryDirectoryFile walks them.
  std::vector<std::string> list(std::string_view directory) {
    std::vector<std::string> names;
    for (const auto& child : vfs_.ResolvePath(directory)->children()) names.push_back(child->name());
    std::sort(names.begin(), names.end());
    return names;
  }

 private:
  static int counter_;
  std::filesystem::path root_;
  VirtualFileSystem vfs_;
};

int ScopedStore::counter_ = 0;

}  // namespace

TEST_CASE("VFS overwrite truncates in place instead of deleting", "[filesystem][vfs]") {
  ScopedStore store;

  runtime::filesystem::File* reader = nullptr;
  FileAction action = FileAction::kDoesNotExist;
  REQUIRE(store.vfs().OpenFile(nullptr, kGuestPath, FileDisposition::kOpen,
                               FileAccess::kGenericRead, false, true, &reader,
                               &action) == X_STATUS_SUCCESS);
  REQUIRE(reader != nullptr);
  CHECK(action == FileAction::kOpened);

  runtime::filesystem::File* writer = nullptr;
  REQUIRE(store.vfs().OpenFile(nullptr, kGuestPath, FileDisposition::kOverwriteIf,
                               FileAccess::kGenericWrite, false, true, &writer,
                               &action) == X_STATUS_SUCCESS);
  REQUIRE(writer != nullptr);
  CHECK(action == FileAction::kOverwritten);
  CHECK(std::filesystem::file_size(store.host_path()) == 0);

  const std::array<uint8_t, 1> payload{'B'};
  size_t written = 0;
  REQUIRE(writer->WriteSync(std::span<const uint8_t>(payload), 0, &written) == X_STATUS_SUCCESS);
  CHECK(written == payload.size());

  std::array<uint8_t, 8> buffer{};
  size_t read = 0;
  CHECK(reader->ReadSync(std::span<uint8_t>(buffer), 0, &read) == X_STATUS_SUCCESS);
  CHECK(read == payload.size());
  CHECK(buffer[0] == 'B');

  writer->Destroy();
  reader->Destroy();

  CHECK(std::filesystem::exists(store.host_path()));
  CHECK(std::filesystem::file_size(store.host_path()) == payload.size());
}

TEST_CASE("VFS overwrite of a file held open by a reader keeps the file", "[filesystem][vfs]") {
  ScopedStore store;

  runtime::filesystem::File* reader = nullptr;
  FileAction action = FileAction::kDoesNotExist;
  REQUIRE(store.vfs().OpenFile(nullptr, kGuestPath, FileDisposition::kOpen,
                               FileAccess::kGenericRead, false, true, &reader,
                               &action) == X_STATUS_SUCCESS);

  runtime::filesystem::File* writer = nullptr;
  REQUIRE(store.vfs().OpenFile(nullptr, kGuestPath, FileDisposition::kSuperscede,
                               FileAccess::kGenericWrite, false, true, &writer,
                               &action) == X_STATUS_SUCCESS);
  CHECK(action == FileAction::kSuperseded);

  writer->Destroy();
  reader->Destroy();

  CHECK(std::filesystem::exists(store.host_path()));
}

TEST_CASE("VFS entry size follows writes and length changes of an open file", "[filesystem][vfs]") {
  // amont 3755349d : listes de dossier et attributs lisent entry->size() sans relire l'hôte
  ScopedStore store;
  runtime::filesystem::File* writer = nullptr;
  FileAction action = FileAction::kDoesNotExist;
  REQUIRE(store.vfs().OpenFile(nullptr, kGuestPath, FileDisposition::kOpen, FileAccess::kGenericWrite,
                               false, true, &writer, &action) == X_STATUS_SUCCESS);
  CHECK(writer->entry()->size() == kOriginal.size());
  const std::array<uint8_t, 6> payload{'1', '2', '3', '4', '5', '6'};
  size_t written = 0;
  REQUIRE(writer->WriteSync(std::span<const uint8_t>(payload), 10, &written) == X_STATUS_SUCCESS);
  CHECK(writer->entry()->size() == 16);
  REQUIRE(writer->WriteSync(std::span<const uint8_t>(payload).first(1), 0, &written) == X_STATUS_SUCCESS);
  CHECK(writer->entry()->size() == 16);  // une écriture interne ne réduit pas
  REQUIRE(writer->SetLength(2) == X_STATUS_SUCCESS);
  CHECK(writer->entry()->size() == 2);
  writer->Destroy();
}

TEST_CASE("DetachDevice hands the device back: its entries outlive the unregistration", "[core][vfs]") {
  ScopedStore store;
  auto* entry = store.vfs().ResolvePath(kGuestPath);
  REQUIRE(entry != nullptr);

  auto device = store.vfs().DetachDevice(kMountPath);
  REQUIRE(device != nullptr);
  CHECK(entry->name() == "savegame.dat");
  CHECK(store.vfs().ResolvePath(kGuestPath) == nullptr);
  CHECK(store.vfs().DetachDevice(kMountPath) == nullptr);
  CHECK_FALSE(store.vfs().UnregisterDevice(kMountPath));
}

TEST_CASE("VFS overwrite of a directory is refused and keeps its content", "[filesystem][vfs]") {
  ScopedStore store;
  store.write("saves/keep.dat", "K");
  for (const auto disposition : {FileDisposition::kOverwriteIf, FileDisposition::kOverwrite, FileDisposition::kSuperscede}) {
    runtime::filesystem::File* file = nullptr;
    FileAction action = FileAction::kDoesNotExist;
    CHECK(store.vfs().OpenFile(nullptr, "test:\\saves", disposition, FileAccess::kGenericWrite, false, false, &file,
                               &action) == X_STATUS_OBJECT_NAME_COLLISION);
  }
  CHECK(std::filesystem::exists(store.root() / "saves/keep.dat"));
}

TEST_CASE("VFS deletes a marked entry when its last file closes", "[filesystem][vfs]") {
  using runtime::filesystem::Entry;
  ScopedStore store;

  SECTION("file open twice") {
    Entry* entry = store.vfs().ResolvePath(kGuestPath);
    REQUIRE(entry != nullptr);
    const auto first = entry->AddHandle(), second = entry->AddHandle();
    CHECK(entry->SetForDeletion(true) == X_STATUS_SUCCESS);
    Entry::RemoveHandle(first, false);
    CHECK(std::filesystem::exists(store.host_path()));
    Entry::RemoveHandle(second, false);
    CHECK_FALSE(std::filesystem::exists(store.host_path()));
    CHECK(store.vfs().ResolvePath(kGuestPath) == nullptr);
  }
  SECTION("mark withdrawn") {
    Entry* entry = store.vfs().ResolvePath(kGuestPath);
    const auto handle = entry->AddHandle();
    CHECK(entry->SetForDeletion(true) == X_STATUS_SUCCESS);
    CHECK(entry->SetForDeletion(false) == X_STATUS_SUCCESS);
    Entry::RemoveHandle(handle, false);
    CHECK(std::filesystem::exists(store.host_path()));
  }
  SECTION("directory") {
    store.write("full/keep.dat", "K");
    std::filesystem::create_directories(store.root() / "empty");
    CHECK(store.vfs().ResolvePath("test:\\full")->SetForDeletion(true) == X_STATUS_DIRECTORY_NOT_EMPTY);

    Entry* empty = store.vfs().ResolvePath("test:\\empty");
    auto handle = empty->AddHandle();
    CHECK(empty->SetForDeletion(true) == X_STATUS_SUCCESS);
    store.write("empty/late.dat", "L");  // created after the mark
    Entry::RemoveHandle(handle, false);
    CHECK(std::filesystem::exists(store.root() / "empty/late.dat"));

    std::filesystem::remove(store.root() / "empty/late.dat");
    handle = empty->AddHandle();
    CHECK(empty->SetForDeletion(true) == X_STATUS_SUCCESS);
    Entry::RemoveHandle(handle, false);
    CHECK_FALSE(std::filesystem::exists(store.root() / "empty"));
  }
  SECTION("file opened to be deleted on close") {
    auto* file = store.open(kGuestPath);
    REQUIRE(file != nullptr);
    file->set_delete_on_close();
    auto* reader = store.open(kGuestPath);  // not marked before that file closes
    REQUIRE(reader != nullptr);
    file->Destroy();
    CHECK(std::filesystem::exists(store.host_path()));
    reader->Destroy();
    CHECK_FALSE(std::filesystem::exists(store.host_path()));
  }
  SECTION("not opened again meanwhile") {
    auto* reader = store.open(kGuestPath);
    REQUIRE(reader != nullptr);
    REQUIRE(reader->entry()->SetForDeletion(true) == X_STATUS_SUCCESS);
    runtime::filesystem::File* file = nullptr;
    FileAction action = FileAction::kDoesNotExist;
    CHECK(store.vfs().OpenFile(nullptr, kGuestPath, FileDisposition::kOverwriteIf, FileAccess::kGenericWrite, false, false, &file,
                               &action) == X_STATUS_DELETE_PENDING);
    reader->Destroy();
    CHECK_FALSE(std::filesystem::exists(store.host_path()));
  }
  SECTION("deleted by its path, or with its folder, while open") {
    store.write("folder/inside.dat", "I");
    auto* file = store.open(kGuestPath);
    auto* inside = store.open("test:\\folder\\inside.dat");
    REQUIRE((file && inside));
    CHECK(store.vfs().DeletePath(kGuestPath));
    CHECK(store.vfs().DeletePath("test:\\folder"));
    CHECK(store.vfs().ResolvePath(kGuestPath) == nullptr);
    CHECK(file->entry()->name() == "savegame.dat");  // still there for the file
    CHECK(inside->entry()->name() == "inside.dat");
    file->Destroy();
    inside->Destroy();
  }
  SECTION("read-only device, and device gone before its files") {
    auto device = std::make_unique<HostPathDevice>("\\ReadOnly", store.root(), true);
    REQUIRE(device->Initialize());
    Entry* entry = device->ResolvePath("savegame.dat");
    REQUIRE(entry != nullptr);
    CHECK(entry->SetForDeletion(true) == X_STATUS_ACCESS_DENIED);
    const auto handle = entry->AddHandle();
    device.reset();
    Entry::RemoveHandle(handle, false);
    CHECK(std::filesystem::exists(store.host_path()));
  }
}

TEST_CASE("VFS rename moves the entry with its name, folder and content", "[filesystem][vfs]") {
  using Names = std::vector<std::string>;
  ScopedStore store;
  auto& vfs = store.vfs();
  auto* entry = vfs.ResolvePath(kGuestPath);
  REQUIRE(entry != nullptr);

  SECTION("same folder") {
    REQUIRE(vfs.RenameEntry(entry, nullptr, "test:\\b.dat", false) == X_STATUS_SUCCESS);
    CHECK(entry->name() == "b.dat");
    CHECK(vfs.ResolvePath("test:\\b.dat") == entry);
    CHECK(vfs.ResolvePath(kGuestPath) == nullptr);
    CHECK(store.list("test:") == Names{"b.dat"});
  }
  SECTION("device path and other folder") {
    std::filesystem::create_directories(store.root() / "sub");
    REQUIRE(vfs.RenameEntry(entry, nullptr, "\\TestStore\\sub\\m.dat", false) == X_STATUS_SUCCESS);
    CHECK(std::filesystem::exists(store.root() / "sub/m.dat"));
    CHECK(store.list("test:") == Names{"sub"});
    CHECK(store.list("test:\\sub") == Names{"m.dat"});
  }
  SECTION("existing target") {
    store.write("other.dat", "0123456789");
    CHECK(vfs.RenameEntry(entry, nullptr, "test:\\other.dat", false) == X_STATUS_OBJECT_NAME_COLLISION);
    CHECK(std::filesystem::file_size(store.root() / "other.dat") == 10);
    REQUIRE(vfs.RenameEntry(entry, nullptr, "test:\\other.dat", true) == X_STATUS_SUCCESS);
    CHECK(store.list("test:") == Names{"other.dat"});
    CHECK(vfs.ResolvePath("test:\\other.dat")->size() == kOriginal.size());
    CHECK(std::filesystem::file_size(store.root() / "other.dat") == kOriginal.size());
  }
  SECTION("folder and what it holds") {
    store.write("old/deep/file.dat", "D");
    auto* file = vfs.ResolvePath("test:\\old\\deep\\file.dat");
    auto* folder = vfs.ResolvePath("test:\\old");
    CHECK(vfs.RenameEntry(folder, nullptr, "test:\\old\\deep\\in", false) == X_STATUS_ACCESS_DENIED);
    REQUIRE(vfs.RenameEntry(folder, nullptr, "test:\\new", false) == X_STATUS_SUCCESS);
    CHECK(vfs.ResolvePath("test:\\new\\deep\\file.dat") == file);
    runtime::filesystem::File* opened = nullptr;
    REQUIRE(file->Open(FileAccess::kGenericRead, &opened) == X_STATUS_SUCCESS);
    opened->Destroy();
  }
  SECTION("missing folder") {
    CHECK(vfs.RenameEntry(entry, nullptr, "test:\\none\\b.dat", false) == X_STATUS_OBJECT_PATH_NOT_FOUND);
    CHECK(std::filesystem::exists(store.host_path()));
  }
}

TEST_CASE("VFS lists a linked folder as a folder, and survives a link to its parent", "[filesystem][vfs]") {
  ScopedStore store;
  store.write("real/a.dat", "A");
  std::filesystem::create_directory_symlink(store.root() / "real", store.root() / "link");
  std::filesystem::create_directory_symlink(store.root(), store.root() / "real/loop");
  std::filesystem::create_symlink(store.root() / "missing", store.root() / "broken");

  HostPathDevice device("\\Links", store.root(), true);
  REQUIRE(device.Initialize());
  auto* link = device.ResolvePath("link");
  REQUIRE(link != nullptr);
  CHECK((link->attributes() & runtime::filesystem::kFileAttributeDirectory) != 0);
  CHECK(link->GetChild("a.dat") != nullptr);
  CHECK(device.ResolvePath("broken") == nullptr);
  auto* loop = device.ResolvePath("real\\loop");
  REQUIRE(loop != nullptr);
  CHECK(loop->child_count() == 0);
}

TEST_CASE("VFS walks folders that link to each other once", "[filesystem][vfs]") {
  ScopedStore store;
  for (const char* from : {"p0", "p1", "p2"}) {
    std::filesystem::create_directories(store.root() / from);
    for (const char* to : {"p0", "p1", "p2"}) {
      if (std::string_view(from) != to) std::filesystem::create_directory_symlink(store.root() / to, store.root() / from / to);
    }
  }
  HostPathDevice device("\\Links", store.root(), true);
  REQUIRE(device.Initialize());
  CHECK(device.ResolvePath("p0\\p1\\p2") != nullptr);
}

TEST_CASE("VFS listing is not disturbed by what is deleted or added on the way", "[filesystem][vfs]") {
  ScopedStore store;
  std::filesystem::remove(store.host_path());
  for (const char* name : {"a", "b", "c", "d", "e", "f"}) store.write(std::string("dir/") + name + ".tmp", "x");
  HostPathDevice device("\\List", store.root(), false);
  REQUIRE(device.Initialize());
  auto* directory = device.ResolvePath("dir");
  REQUIRE(directory != nullptr);
  runtime::filesystem::WildcardEngine all;
  all.SetRule("*.tmp");

  size_t cursor = 0, found = 0;
  while (auto* entry = directory->IterateChildren(all, &cursor)) {  // FindFirstFile, DeleteFile, FindNextFile
    ++found;
    if (found == 2) directory->CreateEntry("late.tmp", runtime::filesystem::kFileAttributeNormal);
    REQUIRE(entry->Delete());
  }
  CHECK(found == 7);
  CHECK(directory->child_count() == 0);
  CHECK(std::filesystem::is_empty(store.root() / "dir"));
}

TEST_CASE("VFS file opened while another thread deletes it", "[filesystem][vfs]") {
  ScopedStore store;
  std::atomic<bool> stop{false};
  std::atomic<int> opened{0};
  const auto work = [&](bool mark) {
    while (!stop) {
      runtime::filesystem::File* file = nullptr;
      FileAction action = FileAction::kDoesNotExist;
      if (store.vfs().OpenFile(nullptr, kGuestPath, FileDisposition::kOpenIf, FileAccess::kGenericRead | FileAccess::kGenericWrite,
                               false, false, &file, &action) != X_STATUS_SUCCESS) {
        continue;
      }
      ++opened;
      if (mark) file->entry()->SetForDeletion(true);
      file->Destroy();
    }
  };
  std::thread first(work, true), second(work, false), third(work, true);
  std::this_thread::sleep_for(std::chrono::milliseconds(500));
  stop = true;
  first.join(), second.join(), third.join();
  CHECK(opened > 100);
}

TEST_CASE("VFS tells which files the guest creates and deletes", "[filesystem][vfs]") {
  using runtime::filesystem::Entry;
  static std::vector<std::string> deleted;
  deleted.clear();
  Entry::set_deleted_listener([](const std::string& path) { deleted.push_back(path); });
  ScopedStore store;
  const auto open = [&](std::string_view path, FileDisposition disposition) {
    runtime::filesystem::File* file = nullptr;
    FileAction action = FileAction::kDoesNotExist;
    REQUIRE(store.vfs().OpenFile(nullptr, path, disposition, FileAccess::kGenericWrite, false, false, &file, &action) == X_STATUS_SUCCESS);
    return file;
  };

  auto* file = open("test:\\new.dat", FileDisposition::kCreate);
  CHECK(file->created());
  REQUIRE(file->entry()->SetForDeletion(true) == X_STATUS_SUCCESS);
  CHECK(deleted.empty());
  file->Destroy();
  CHECK(deleted == std::vector<std::string>{"\\TestStore\\new.dat"});

  file = open(kGuestPath, FileDisposition::kOverwriteIf);  // replaced, not created
  CHECK_FALSE(file->created());
  file->Destroy();
  CHECK(store.vfs().DeletePath(kGuestPath));
  CHECK(deleted.size() == 2);

  store.write("gone.dat", "G");
  REQUIRE(store.vfs().ResolvePath("test:\\gone.dat") != nullptr);
  std::filesystem::remove(store.root() / "gone.dat");  // by the host
  CHECK(store.open("test:\\gone.dat") == nullptr);
  CHECK(deleted.size() == 2);
  Entry::set_deleted_listener(nullptr);
}
