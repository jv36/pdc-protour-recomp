// Walk-in cutscene extension for custom/general characters.
//
// The environment assets (Envs/env_01..07.xbox360) contain the scripted player entrance as
// a "Walkon_1" CUTS cutscene: a duration plus CTAC/CTTR camera tracks and timed CTEV events
// (camera cuts, animation changes, fades and the end marker). By default each player's
// walk-in runs for ~20 seconds with six camera cuts. This module builds a patched copy of
// the environment on demand with:
//   * a longer cutscene duration (+12 s by default),
//   * the fade-out event and end event moved to the new end,
//   * additional camera-cut events inserted across the extra time, cycling through the
//     cutscene's existing cameras (Handcam, Crowdcam1, walkcam, Camera 0, Stagecam1,
//     Flycam1).
// The CUTS header stores action and event counts; the event count is increased for the
// inserted CTEV chunks. The archive is rebuilt with corrected RSFL target offsets.

#include "walkout_patch.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <mutex>

#include <rex/filesystem/file_stat.h>
#include <rex/filesystem/file_system_error.h>
#include <rex/logging/log_category.h>

#include "gui_patch.h"

namespace {

using u8 = std::uint8_t;
using u32 = std::uint32_t;
using u64 = std::uint64_t;

u32 ReadBe32(const u8* p) {
  return (static_cast<u32>(p[0]) << 24) | (static_cast<u32>(p[1]) << 16) |
         (static_cast<u32>(p[2]) << 8) | static_cast<u32>(p[3]);
}
void WriteBe32(u8* p, u32 v) {
  p[0] = static_cast<u8>(v >> 24);
  p[1] = static_cast<u8>(v >> 16);
  p[2] = static_cast<u8>(v >> 8);
  p[3] = static_cast<u8>(v);
}
float ReadBeFloat(const u8* p) {
  return std::bit_cast<float>(ReadBe32(p));
}
void WriteBeFloat(u8* p, float v) {
  WriteBe32(p, std::bit_cast<u32>(v));
}
u32 ReadLe32(const u8* p) {
  return static_cast<u32>(p[0]) | (static_cast<u32>(p[1]) << 8) |
         (static_cast<u32>(p[2]) << 16) | (static_cast<u32>(p[3]) << 24);
}
void WriteLe32(u8* p, u32 v) {
  p[0] = static_cast<u8>(v);
  p[1] = static_cast<u8>(v >> 8);
  p[2] = static_cast<u8>(v >> 16);
  p[3] = static_cast<u8>(v >> 24);
}

struct Chunk {
  size_t pos = 0;
  u32 size = 0;
  std::array<u8, 4> id{};
  std::vector<u8> raw;
};

bool IsId(const std::array<u8, 4>& id, const char* tag) {
  return std::memcmp(id.data(), tag, 4) == 0;
}

struct CtEvent {
  u32 type = 0;
  float time = 0.0f;
  size_t name_aligned_end = 8;
  std::vector<u8> tail;
};

bool ParseCtEvent(const std::vector<u8>& raw, CtEvent& out) {
  if (raw.size() < 16 + 8) return false;
  const u8* body = raw.data() + 16;
  const size_t body_size = raw.size() - 16;
  out.type = ReadBe32(body);
  out.time = ReadBeFloat(body + 4);
  size_t z = 8;
  while (z < body_size && body[z] != 0) ++z;
  if (z >= body_size) return false;
  size_t p = z + 1;
  while ((p & 3u) != 0) ++p;
  if (p > body_size) return false;
  out.name_aligned_end = p;
  out.tail.assign(body + p, body + body_size);
  return true;
}

std::vector<u8> BuildCameraEvent(const std::vector<u8>& template_raw, float time,
                                 const std::string& name, const std::vector<u8>& tail) {
  std::vector<u8> body(8 + name.size() + 1, 0);
  WriteBe32(body.data(), 0x11);
  WriteBeFloat(body.data() + 4, time);
  std::memcpy(body.data() + 8, name.data(), name.size());
  while ((body.size() & 3u) != 0) body.push_back(0);
  body.insert(body.end(), tail.begin(), tail.end());

  std::vector<u8> raw(16 + body.size(), 0);
  if (template_raw.size() >= 16) std::memcpy(raw.data(), template_raw.data(), 16);
  WriteBe32(raw.data() + 4, static_cast<u32>(raw.size()));
  std::memcpy(raw.data() + 16, body.data(), body.size());
  return raw;
}

bool LoadFileBytes(const std::filesystem::path& path, std::vector<u8>& out) {
  std::ifstream in(path, std::ios::binary);
  if (!in) return false;
  in.seekg(0, std::ios::end);
  const std::streamoff n = in.tellg();
  if (n < 0) return false;
  in.seekg(0, std::ios::beg);
  out.resize(static_cast<size_t>(n));
  if (n > 0 && !in.read(reinterpret_cast<char*>(out.data()), n)) return false;
  return true;
}

std::string LowerAscii(std::string s) {
  for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return s;
}

std::string NormalizeRel(std::string_view path) {
  std::string s(path);
  for (char& c : s) {
    if (c == '/') c = '\\';
  }
  while (!s.empty() && s.front() == '\\') s.erase(s.begin());
  while (!s.empty() && s.back() == '\\') s.pop_back();
  return s;
}

rex::filesystem::FileStat MakeStat(const std::string& name, const std::string& path, bool dir) {
  rex::filesystem::FileStat st;
  st.name = name;
  st.path = path;
  st.absolute_path = "\\Device\\Harddisk0\\Partition1\\" + path;
  st.attributes = dir ? rex::filesystem::FileAttributes::kDirectory
                      : rex::filesystem::FileAttributes::kNormal;
  return st;
}

// Extra camera-cut events inserted by PatchWalkoutEnvironment. The schedule is based on
// the stock ~20 s walk-in duration so the inserted chunk sizes (and therefore the patched
// file size reported to the VFS cache) are known without decompressing the environment.
std::vector<std::pair<float, std::string>> WalkoutCameraSchedule(int extra_seconds) {
  static const char* const kCameras[] = {"Handcam", "Crowdcam1", "walkcam",
                                         "Camera 0", "Stagecam1", "Flycam1"};
  std::vector<std::pair<float, std::string>> out;
  if (extra_seconds <= 0) return out;
  const float first_time = 20.8f;
  const float last_time = 20.0f + static_cast<float>(extra_seconds) - 1.1f;
  size_t i = 0;
  for (float t = first_time; t <= last_time + 0.001f; t += 2.0f) {
    out.emplace_back(t, kCameras[i % (sizeof(kCameras) / sizeof(kCameras[0]))]);
    ++i;
  }
  return out;
}

u32 AlignedEventNameSize(const std::string& name) {
  u32 n = static_cast<u32>(name.size() + 1);
  return (n + 3u) & ~3u;
}

u64 WalkoutPatchSizeDelta(int extra_seconds) {
  constexpr u64 kCameraTail = 24;  // 6 big-endian u32 fields after the event name
  u64 delta = 0;
  for (const auto& ev : WalkoutCameraSchedule(extra_seconds)) {
    delta += 16 + 8 + AlignedEventNameSize(ev.second) + kCameraTail;
  }
  return delta;
}

// Decompressed size of an asset file (sum of XCTD segment sizes, or raw size).
bool ReadAssetRawSize(const std::filesystem::path& path, u64& out) {
  std::ifstream in(path, std::ios::binary);
  if (!in) return false;
  in.seekg(0, std::ios::end);
  const std::streamoff file_size_off = in.tellg();
  if (file_size_off < 0) return false;
  const u64 file_size = static_cast<u64>(file_size_off);
  in.seekg(0, std::ios::beg);
  u8 header[16] = {};
  if (file_size >= 16 && !in.read(reinterpret_cast<char*>(header), 16)) return false;
  if (file_size < 16 || header[0] != 0x0F || header[1] != 0xF5 || header[2] != 0x12 ||
      header[3] != 0xED) {
    out = file_size;
    return true;
  }
  const u32 flags = ReadBe32(header + 12);
  const u32 segs = (flags >> 6) & 0xFFFF;
  const u32 bps_code = (flags >> 22) & 3;
  const u32 table_bits = 20 + ((flags & 0x00C00000u) ? 12 : 0);
  const u32 table_words = (table_bits * segs + 31) >> 5;
  const u32 table_bytes = table_words * 4;
  if (segs == 0) {
    out = file_size - 16;
    return true;
  }
  if (bps_code != 0 && bps_code != 1) return false;
  if (16ull + table_bytes > file_size || table_bytes > (1u << 20)) return false;
  std::vector<u8> table(table_bytes);
  if (!in.read(reinterpret_cast<char*>(table.data()), table_bytes)) return false;
  u64 total = 0;
  if (bps_code == 1) {
    for (u32 i = 0; i < segs; ++i) total += ReadBe32(table.data() + i * 4);
    out = total;
    return true;
  }
  u32 bits = 0, old = 0, num = 0;
  size_t pos = 0;
  for (u32 i = 0; i < segs; ++i) {
    bits = (bits + 20) & 31;
    if (bits > 0 && bits <= 20) {
      if (pos + 4 > table.size()) return false;
      num = ReadBe32(table.data() + pos);
      pos += 4;
    } else {
      num = old;
      old = 0;
    }
    if (bits == 0) {
      total += num;
      old = 0;
    } else {
      const u32 low = old << bits;
      total += (num >> (32 - bits)) | low;
      old = num & ((1u << (32 - bits)) - 1);
    }
  }
  out = total;
  return true;
}

}  // namespace

bool PatchWalkoutEnvironment(const std::vector<u8>& source, int extra_seconds,
                             std::vector<u8>& out, int* cameras_added) {
  if (cameras_added) *cameras_added = 0;
  if (extra_seconds <= 0 || source.size() < 24 || std::memcmp(source.data(), "Asura   ", 8) != 0) {
    return false;
  }

  // Parse top-level chunks and trailing bytes (same scan as the toolkit's parse_raw_chunks).
  std::vector<Chunk> chunks;
  size_t pos = 8;
  size_t tail_pos = source.size();
  while (pos + 4 <= source.size()) {
    if (source[pos] == 0 && source[pos + 1] == 0 && source[pos + 2] == 0 &&
        source[pos + 3] == 0) {
      tail_pos = pos;
      break;
    }
    if (pos + 16 > source.size()) return false;
    const u32 size = ReadBe32(source.data() + pos + 4);
    if (size < 16 || pos + size > source.size()) return false;
    Chunk ch;
    ch.pos = pos;
    ch.size = size;
    std::memcpy(ch.id.data(), source.data() + pos, 4);
    ch.raw.assign(source.begin() + static_cast<std::ptrdiff_t>(pos),
                  source.begin() + static_cast<std::ptrdiff_t>(pos + size));
    chunks.push_back(std::move(ch));
    pos += size;
  }
  if (chunks.empty()) return false;

  // Locate the Walkon_1 CUTS chunk and its group (up to the next CUTS chunk).
  size_t cut_idx = static_cast<size_t>(-1);
  for (size_t i = 0; i < chunks.size(); ++i) {
    if (!IsId(chunks[i].id, "STUC")) continue;  // on-disk id for CUTS
    const auto& raw = chunks[i].raw;
    if (raw.size() < 16 + 52) continue;
    const u8* body = raw.data() + 16;
    if (std::memcmp(body + 20, "Walkon_1", 8) == 0 && body[28] == 0) {
      cut_idx = i;
      break;
    }
  }
  if (cut_idx == static_cast<size_t>(-1)) return false;

  size_t group_end = chunks.size();
  for (size_t i = cut_idx + 1; i < chunks.size(); ++i) {
    if (IsId(chunks[i].id, "STUC")) {
      group_end = i;
      break;
    }
  }

  std::vector<u8> cut_raw = chunks[cut_idx].raw;
  const float old_duration = ReadBeFloat(cut_raw.data() + 16 + 0x30);
  if (old_duration < 5.0f || old_duration > 120.0f) return false;
  const float new_duration = old_duration + static_cast<float>(extra_seconds);

  size_t end_idx = static_cast<size_t>(-1);
  std::vector<size_t> fade_indices;
  std::vector<u8> template_raw;
  std::vector<u8> camera_tail;
  u32 cam_ctac_count = 0;
  for (size_t i = cut_idx + 1; i < group_end; ++i) {
    if (!IsId(chunks[i].id, "VETC")) continue;  // on-disk id for CTEV
    CtEvent ev;
    if (!ParseCtEvent(chunks[i].raw, ev)) continue;
    if (ev.type == 0x11 && template_raw.empty()) {
      template_raw = chunks[i].raw;
      camera_tail = ev.tail;
      ++cam_ctac_count;
    } else if (ev.type == 0x11) {
      ++cam_ctac_count;
    }
    if (ev.type == 0x0a) fade_indices.push_back(i);
    if (ev.type == 7) end_idx = i;
  }
  (void)cam_ctac_count;
  if (end_idx == static_cast<size_t>(-1) || template_raw.empty()) return false;

  // Build extra camera-cut events across the appended time.
  const auto schedule = WalkoutCameraSchedule(extra_seconds);
  if (schedule.empty()) return false;
  std::vector<std::vector<u8>> inserted;
  inserted.reserve(schedule.size());
  for (const auto& [time, name] : schedule) {
    inserted.push_back(BuildCameraEvent(template_raw, time, name, camera_tail));
  }

  // Update CUTS header: duration and event count.
  const u32 old_event_count = ReadBe32(cut_raw.data() + 16 + 4);
  WriteBe32(cut_raw.data() + 16 + 4,
            old_event_count + static_cast<u32>(inserted.size()));
  WriteBeFloat(cut_raw.data() + 16 + 0x30, new_duration);

  // Move fade/end events to the new end of the cutscene.
  std::unordered_map<size_t, std::vector<u8>> modified;
  modified[cut_idx] = cut_raw;
  for (size_t fi : fade_indices) {
    std::vector<u8> raw = chunks[fi].raw;
    if (raw.size() >= 16 + 8) WriteBeFloat(raw.data() + 16 + 4, new_duration - 0.8f);
    modified[fi] = std::move(raw);
  }
  {
    std::vector<u8> raw = chunks[end_idx].raw;
    if (raw.size() >= 16 + 8) WriteBeFloat(raw.data() + 16 + 4, new_duration);
    modified[end_idx] = std::move(raw);
  }

  // Layout: insert the new CTEV chunks immediately before the end event chunk.
  struct OutChunk {
    size_t old_pos = 0;  // 0 for inserted chunks
    std::vector<u8> raw;
  };
  std::vector<OutChunk> out_chunks;
  out_chunks.reserve(chunks.size() + inserted.size());
  for (size_t i = 0; i < chunks.size(); ++i) {
    if (i == end_idx) {
      for (const auto& ins : inserted) out_chunks.push_back(OutChunk{0, ins});
    }
    auto it = modified.find(i);
    if (it != modified.end()) {
      out_chunks.push_back(OutChunk{chunks[i].pos, it->second});
    } else {
      out_chunks.push_back(OutChunk{chunks[i].pos, chunks[i].raw});
    }
  }

  // Map old chunk offsets to new chunk offsets.
  std::unordered_map<size_t, size_t> old_to_new;
  size_t cursor = 8;
  for (const auto& och : out_chunks) {
    if (och.old_pos != 0) old_to_new[och.old_pos] = cursor;
    cursor += och.raw.size();
  }

  // Re-target RSFL directory entries (stored relative to the RSFL chunk itself).
  for (auto& och : out_chunks) {
    if (och.raw.size() < 20 || std::memcmp(och.raw.data(), "LFSR", 4) != 0) continue;
    u8* raw = och.raw.data();
    const size_t raw_size = och.raw.size();
    const size_t body_size = raw_size - 16;
    const u32 count = ReadBe32(raw + 16);
    size_t p = 4;
    for (u32 e = 0; e < count; ++e) {
      const size_t name_start = p;
      while (p < body_size && raw[16 + p] != 0) ++p;
      if (p >= body_size) break;
      ++p;
      while (((p - name_start) & 3u) != 0) ++p;
      if (p + 12 > body_size) break;
      const u32 stored = ReadLe32(raw + 16 + p);
      const size_t old_target = static_cast<size_t>(stored) + raw_size;
      auto it = old_to_new.find(old_target);
      if (it != old_to_new.end()) {
        const size_t new_stored = it->second - raw_size;
        WriteLe32(raw + 16 + p, static_cast<u32>(new_stored));
      }
      p += 12;
    }
  }

  out.clear();
  out.reserve(cursor + (source.size() - tail_pos));
  const char magic[8] = {'A', 's', 'u', 'r', 'a', ' ', ' ', ' '};
  out.insert(out.end(), magic, magic + 8);
  for (const auto& och : out_chunks) {
    out.insert(out.end(), och.raw.begin(), och.raw.end());
  }
  if (tail_pos < source.size()) {
    out.insert(out.end(), source.begin() + static_cast<std::ptrdiff_t>(tail_pos),
               source.end());
  }
  if (cameras_added) *cameras_added = static_cast<int>(inserted.size());
  return true;
}

WalkoutEnvProvider::WalkoutEnvProvider(std::filesystem::path game_root, int extra_seconds)
    : extra_seconds_(extra_seconds) {
  std::error_code ec;
  std::vector<std::filesystem::path> env_dirs = {
      game_root / "Envs",
      game_root / "assets" / "Envs",
  };
  for (int i = 1; i <= 7; ++i) {
    char name[32];
    std::snprintf(name, sizeof(name), "env_%02d.xbox360", i);
    for (const auto& dir : env_dirs) {
      const auto file = dir / name;
      if (std::filesystem::is_regular_file(file, ec)) {
        Entry entry;
        entry.name = name;
        entry.source = file;
        entries_.push_back(std::move(entry));
        break;
      }
    }
  }
}

const WalkoutEnvProvider::Entry* WalkoutEnvProvider::FindEntry(std::string_view path) const {
  const std::string norm = LowerAscii(NormalizeRel(path));
  for (const auto& e : entries_) {
    if (LowerAscii("Envs\\" + e.name) == norm) return &e;
  }
  return nullptr;
}

WalkoutEnvProvider::Entry* WalkoutEnvProvider::FindEntryMutable(std::string_view path) {
  const std::string norm = LowerAscii(NormalizeRel(path));
  for (auto& e : entries_) {
    if (LowerAscii("Envs\\" + e.name) == norm) return &e;
  }
  return nullptr;
}

u64 WalkoutEnvProvider::PatchedSize(const Entry& entry) const {
  if (entry.patched_size != 0) return entry.patched_size;
  u64 raw_size = 0;
  if (!ReadAssetRawSize(entry.source, raw_size)) return 0;
  entry.patched_size = raw_size + WalkoutPatchSizeDelta(extra_seconds_);
  return entry.patched_size;
}

std::shared_ptr<const std::vector<u8>> WalkoutEnvProvider::LoadPatched(const Entry& entry) {
  const std::string key = LowerAscii(entry.name);
  {
    std::lock_guard<std::mutex> lock(cache_mutex_);
    auto it = cache_.find(key);
    if (it != cache_.end()) return it->second;
  }

  std::vector<u8> source_file;
  if (!LoadFileBytes(entry.source, source_file)) return nullptr;
  std::vector<u8> raw;
  if (!DecompressAssetIfXctd(source_file, raw) || raw.size() < 24 ||
      std::memcmp(raw.data(), "Asura   ", 8) != 0) {
    REXLOG_WARN("mods: walkout patch: could not decode {}", entry.source.string());
    return nullptr;
  }
  std::vector<u8> patched;
  int cameras = 0;
  if (PatchWalkoutEnvironment(raw, extra_seconds_, patched, &cameras)) {
    REXLOG_INFO("mods: walkout cutscene extended in {} (+{}s, +{} camera cuts)",
                entry.name, extra_seconds_, cameras);
  } else {
    patched = std::move(raw);
    REXLOG_WARN("mods: walkout patch: no Walkon_1 cutscene in {}; using original",
                entry.source.string());
  }
  auto shared = std::make_shared<const std::vector<u8>>(std::move(patched));
  {
    std::lock_guard<std::mutex> lock(cache_mutex_);
    cache_[key] = shared;
  }
  return shared;
}

namespace {

class EnvReader final : public rex::filesystem::IFileReader {
 public:
  explicit EnvReader(std::shared_ptr<const std::vector<u8>> data) : data_(std::move(data)) {}
  u64 GetSize() const override { return data_ ? static_cast<u64>(data_->size()) : 0; }
  rex::Result<size_t> Read(std::span<u8> buffer, u64 offset) override {
    if (!data_) return static_cast<size_t>(0);
    if (offset >= data_->size()) return static_cast<size_t>(0);
    const size_t available = data_->size() - static_cast<size_t>(offset);
    const size_t n = std::min(buffer.size(), available);
    std::memcpy(buffer.data(), data_->data() + offset, n);
    return n;
  }

 private:
  std::shared_ptr<const std::vector<u8>> data_;
};

}  // namespace

rex::Result<rex::filesystem::FileStat> WalkoutEnvProvider::Stat(std::string_view path) {
  const std::string norm = NormalizeRel(path);
  if (norm.empty()) return MakeStat("", "", true);
  if (LowerAscii(norm) == "envs") return MakeStat("Envs", "Envs", true);
  if (Entry* e = FindEntryMutable(path)) {
    auto st = MakeStat(e->name, "Envs\\" + e->name, false);
    st.size = PatchedSize(*e);
    st.allocation_size = (st.size + 0x1FFull) & ~0x1FFull;
    return st;
  }
  return std::unexpected(rex::filesystem::BuildError(
      rex::filesystem::FileSystemError::kNotFound, "walkout provider: not found"));
}

rex::Result<std::vector<rex::filesystem::FileStat>> WalkoutEnvProvider::List(
    std::string_view path) {
  const std::string norm = NormalizeRel(path);
  std::vector<rex::filesystem::FileStat> out;
  if (norm.empty()) {
    out.push_back(MakeStat("Envs", "Envs", true));
    return out;
  }
  if (LowerAscii(norm) == "envs") {
    out.reserve(entries_.size());
    for (const auto& e : entries_) {
      auto st = MakeStat(e.name, "Envs\\" + e.name, false);
      st.size = PatchedSize(e);
      st.allocation_size = (st.size + 0x1FFull) & ~0x1FFull;
      out.push_back(std::move(st));
    }
    return out;
  }
  return std::unexpected(rex::filesystem::BuildError(
      rex::filesystem::FileSystemError::kNotFound, "walkout provider: not found"));
}

rex::Result<std::unique_ptr<rex::filesystem::IFileReader>> WalkoutEnvProvider::Open(
    std::string_view path) {
  const Entry* e = FindEntry(path);
  if (!e) {
    return std::unexpected(rex::filesystem::BuildError(
        rex::filesystem::FileSystemError::kNotFound, "walkout provider: not found"));
  }
  auto data = LoadPatched(*e);
  if (!data) {
    return std::unexpected(rex::filesystem::BuildError(
        rex::filesystem::FileSystemError::kCorrupt, "walkout provider: cannot load environment"));
  }
  return std::unique_ptr<rex::filesystem::IFileReader>(new EnvReader(std::move(data)));
}
