#pragma once

#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include <rex/filesystem/file_system_provider.h>

// Extends the Walkon_1 walk-in cutscene in an environment asset (raw Asura archive):
//   - adds extra_seconds to the cutscene duration and moves its fade/end events to match
//   - inserts additional camera-cut events cycling through the cutscene's existing cameras
// The archive is resized to make room for the new CTEV event chunks and its RSFL directory
// is re-targeted. Returns false when the environment has no Walkon_1 cutscene.
bool PatchWalkoutEnvironment(const std::vector<std::uint8_t>& source, int extra_seconds,
                             std::vector<std::uint8_t>& out, int* cameras_added = nullptr);

// Lazy read-only VFS overlay provider: exposes Envs/env_01..07.xbox360. Each environment
// is decompressed (XCTD) and patched only when the title first opens it, then cached in
// memory for the process. Mods mounted above this provider still override it.
class WalkoutEnvProvider final : public rex::filesystem::IFileSystemProvider {
 public:
  WalkoutEnvProvider(std::filesystem::path game_root, int extra_seconds);

  size_t env_count() const { return entries_.size(); }
  int extra_seconds() const { return extra_seconds_; }

  rex::Result<rex::filesystem::FileStat> Stat(std::string_view path) override;
  rex::Result<std::vector<rex::filesystem::FileStat>> List(std::string_view path) override;
  rex::Result<std::unique_ptr<rex::filesystem::IFileReader>> Open(std::string_view path) override;

 private:
  struct Entry {
    std::string name;
    std::filesystem::path source;
    mutable std::uint64_t patched_size = 0;
  };
  const Entry* FindEntry(std::string_view path) const;
  Entry* FindEntryMutable(std::string_view path);
  std::uint64_t PatchedSize(const Entry& entry) const;
  std::shared_ptr<const std::vector<std::uint8_t>> LoadPatched(const Entry& entry);

  int extra_seconds_ = 0;
  std::vector<Entry> entries_;
  mutable std::mutex cache_mutex_;
  std::unordered_map<std::string, std::shared_ptr<const std::vector<std::uint8_t>>> cache_;
};
