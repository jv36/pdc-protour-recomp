// Runtime GUI overlay generation for the main menu Quit Game row.
//
// Reads the player's own GUIMenu/Front_End.guiBE (decompressing XCTD/LZX when needed),
// inserts a cloned/patched "Quit Game" button + ActiveWidget info text into the
// FE_main_menu UIMP chunk, fixes chunk sizes/RSFL offsets and writes an uncompressed
// Asura asset into the generated VFS overlay folder.

#include "gui_patch.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

#include <rex/logging/log_category.h>

namespace {

using u8 = std::uint8_t;
using u16 = std::uint16_t;
using u32 = std::uint32_t;
using u64 = std::uint64_t;

u32 ReadBe32(const std::vector<u8>& d, size_t off) {
  return (static_cast<u32>(d[off]) << 24) | (static_cast<u32>(d[off + 1]) << 16) |
         (static_cast<u32>(d[off + 2]) << 8) | static_cast<u32>(d[off + 3]);
}
void WriteBe32(std::vector<u8>& d, size_t off, u32 v) {
  d[off + 0] = static_cast<u8>(v >> 24);
  d[off + 1] = static_cast<u8>(v >> 16);
  d[off + 2] = static_cast<u8>(v >> 8);
  d[off + 3] = static_cast<u8>(v);
}
void AppendBe32(std::vector<u8>& d, u32 v) {
  d.push_back(static_cast<u8>(v >> 24));
  d.push_back(static_cast<u8>(v >> 16));
  d.push_back(static_cast<u8>(v >> 8));
  d.push_back(static_cast<u8>(v));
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

// ---------------------------------------------------------------------------
// XCTD (Xbox 360 LZX) decompressor, ported from the project's Python toolkit.
// ---------------------------------------------------------------------------

constexpr u8 kXctdMagic[4] = {0x0F, 0xF5, 0x12, 0xED};

constexpr int kLzxMinMatch = 2;
constexpr int kLzxNumChars = 256;
constexpr int kLzxPreeTreeNumElements = 20;
constexpr int kLzxAlignedNumElements = 8;
constexpr int kLzxNumPrimaryLengths = 7;
constexpr int kLzxNumSecondaryLengths = 249;
constexpr int kLzxPretreeMaxSymbols = 20;
constexpr int kLzxPretreeTableBits = 6;
constexpr int kLzxMaintreeMaxSymbols = 256 + 290 * 8;
constexpr int kLzxMaintreeTableBits = 12;
constexpr int kLzxLengthMaxSymbols = 250;
constexpr int kLzxLengthTableBits = 12;
constexpr int kLzxAlignedMaxSymbols = 8;
constexpr int kLzxAlignedTableBits = 7;
constexpr int kLzxFrameSize = 32768;
constexpr int kLzxLenTableSafety = 64;
constexpr int kHuffMaxBits = 16;
constexpr u16 kHuffSentinel = 0xFFFF;

constexpr u32 kPositionSlots[7] = {30, 32, 34, 36, 38, 42, 50};
constexpr u8 kExtraBits[36] = {0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7,
                               8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13, 14, 14, 15, 15,
                               16, 16};

struct LzxBitReader {
  const std::vector<u8>* data = nullptr;
  size_t pos = 0;
  size_t end = 0;
  u32 bit_buffer = 0;
  int bits_left = 0;

  void Init(const std::vector<u8>& bytes) {
    data = &bytes;
    pos = 0;
    end = bytes.size();
    bit_buffer = 0;
    bits_left = 0;
  }
  u16 ReadWord() {
    const u8 b0 = pos < end ? (*data)[pos] : 0;
    const u8 b1 = pos + 1 < end ? (*data)[pos + 1] : 0;
    pos += 2;
    return static_cast<u16>((b1 << 8) | b0);
  }
  void Ensure(int nbits) {
    while (bits_left < nbits) {
      const u32 word = ReadWord();
      bit_buffer |= word << (32 - 16 - bits_left);
      bits_left += 16;
    }
  }
  u32 Peek(int nbits) {
    if (nbits <= 0) return 0;
    return (bit_buffer >> (32 - nbits)) & ((nbits == 32) ? 0xFFFFFFFFu : ((1u << nbits) - 1));
  }
  void Remove(int nbits) {
    if (nbits <= 0) return;
    bit_buffer = (bit_buffer << nbits);
    bits_left -= nbits;
  }
  u32 ReadBits(int nbits) {
    if (nbits <= 0) return 0;
    Ensure(nbits);
    const u32 value = bit_buffer >> (32 - nbits);
    bit_buffer <<= nbits;
    bits_left -= nbits;
    return value;
  }
};

bool MakeDecodeTable(std::vector<u16>& table, int nsyms, int nbits,
                     const std::vector<int>& lengths) {
  const size_t table_size = static_cast<size_t>(1u << nbits) + static_cast<size_t>(nsyms) * 2 + 16;
  table.assign(table_size, 0);
  int pos = 0;
  const int table_mask = 1 << nbits;
  int bit_mask = table_mask >> 1;
  for (int bit_num = 1; bit_num <= nbits; ++bit_num) {
    for (int sym = 0; sym < nsyms; ++sym) {
      if (lengths[sym] != bit_num) continue;
      const int leaf = pos;
      pos += bit_mask;
      if (pos > table_mask) return false;
      for (int k = 0; k < bit_mask; ++k) {
        table[static_cast<size_t>(leaf + k)] = static_cast<u16>(sym);
      }
    }
    bit_mask >>= 1;
  }
  if (pos == table_mask) return true;
  for (int sym = pos; sym < table_mask; ++sym) table[static_cast<size_t>(sym)] = kHuffSentinel;
  int next_symbol = (table_mask >> 1) < nsyms ? nsyms : (table_mask >> 1);
  pos <<= 16;
  int table_mask2 = table_mask << 16;
  bit_mask = 1 << 15;
  for (int bit_num = nbits + 1; bit_num <= kHuffMaxBits; ++bit_num) {
    for (int sym = 0; sym < nsyms; ++sym) {
      if (lengths[sym] != bit_num) continue;
      if (pos >= table_mask2) return false;
      int leaf = pos >> 16;
      for (int fill = 0; fill < bit_num - nbits; ++fill) {
        if (table[static_cast<size_t>(leaf)] == kHuffSentinel) {
          table[static_cast<size_t>(next_symbol * 2)] = kHuffSentinel;
          table[static_cast<size_t>(next_symbol * 2 + 1)] = kHuffSentinel;
          table[static_cast<size_t>(leaf)] = static_cast<u16>(next_symbol);
          ++next_symbol;
        }
        leaf = table[static_cast<size_t>(leaf)] << 1;
        if ((pos >> (15 - fill)) & 1) ++leaf;
        if (leaf < 0 || static_cast<size_t>(leaf) >= table.size()) return false;
      }
      table[static_cast<size_t>(leaf)] = static_cast<u16>(sym);
      pos += bit_mask;
      if (pos > table_mask2) return false;
    }
    bit_mask >>= 1;
  }
  if (pos != table_mask2) {
    for (int sym = 0; sym < nsyms; ++sym) {
      if (lengths[sym] != 0) return false;
    }
  }
  return true;
}

int ReadHuffSym(LzxBitReader& br, const std::vector<u16>& table, const std::vector<int>& lengths,
                int nsyms, int nbits) {
  br.Ensure(16);
  int sym = table[static_cast<size_t>(br.Peek(nbits))];
  if (sym >= nsyms) {
    u32 mask = 1u << (32 - nbits);
    while (true) {
      mask >>= 1;
      if (mask == 0) return -1;
      if (br.bit_buffer & mask) sym = (sym << 1) | 1;
      else sym = sym << 1;
      if (sym < 0 || static_cast<size_t>(sym) >= table.size()) return -1;
      sym = table[static_cast<size_t>(sym)];
      if (sym < nsyms) break;
    }
  }
  if (sym < 0 || sym >= static_cast<int>(lengths.size())) return -1;
  const int sym_len = lengths[static_cast<size_t>(sym)];
  if (sym_len <= 0) return -1;
  br.Remove(sym_len);
  return sym;
}

class LzxDecoder {
 public:
  explicit LzxDecoder(int window_bits)
      : window_bits_(window_bits),
        window_size_(1u << window_bits),
        num_offsets_(kPositionSlots[window_bits - 15] << 3),
        window_(window_size_, 0),
        pretree_len_(kLzxPretreeMaxSymbols + kLzxLenTableSafety, 0),
        maintree_len_(kLzxMaintreeMaxSymbols + kLzxLenTableSafety, 0),
        length_len_(kLzxLengthMaxSymbols + kLzxLenTableSafety, 0),
        aligned_len_(kLzxAlignedMaxSymbols + kLzxLenTableSafety, 0) {}

  bool Decompress(const std::vector<u8>& data, int out_length, std::vector<u8>& out) {
    out.assign(static_cast<size_t>(out_length), 0);
    LzxBitReader br;
    br.Init(data);
    const int window_size = static_cast<int>(window_size_);
    int window_posn = window_posn_;
    int frame_posn = frame_posn_;
    int frame = frame_;
    u32 R0 = r0_, R1 = r1_, R2 = r2_;
    int out_pos = 0;
    int offset = 0;
    const int end_frame = (offset + out_length) / kLzxFrameSize + 1;

    auto fail = [] { return false; };

    while (frame < end_frame) {
      if (!header_read_) {
        const u32 intel = br.ReadBits(1);
        u32 i = 0, j = 0;
        if (intel) {
          i = br.ReadBits(16);
          j = br.ReadBits(16);
        }
        intel_filesize_ = (i << 16) | j;
        header_read_ = true;
      }
      int frame_size = kLzxFrameSize;
      if (out_length && (out_length - offset) < frame_size) {
        frame_size = out_length - offset;
      }
      int bytes_todo = frame_posn + frame_size - window_posn;
      while (bytes_todo > 0) {
        if (block_remaining_ == 0) {
          if (block_type_ == 3 && (block_length_ & 1)) br.pos += 1;
          block_type_ = static_cast<int>(br.ReadBits(3));
          const u32 i = br.ReadBits(16);
          const u32 j = br.ReadBits(8);
          block_remaining_ = block_length_ = static_cast<int>((i << 8) | j);
          if (block_type_ == 2) {
            for (int k = 0; k < 8; ++k) aligned_len_[static_cast<size_t>(k)] = static_cast<int>(br.ReadBits(3));
            if (!MakeDecodeTable(aligned_table_, kLzxAlignedMaxSymbols, kLzxAlignedTableBits,
                                 aligned_len_)) {
              return fail();
            }
          }
          if (block_type_ == 2 || block_type_ == 1) {
            if (!ReadLengths(br, maintree_len_, 0, 256)) return fail();
            if (!ReadLengths(br, maintree_len_, 256, 256 + num_offsets_)) return fail();
            if (!MakeDecodeTable(maintree_table_, kLzxMaintreeMaxSymbols, kLzxMaintreeTableBits,
                                 maintree_len_)) {
              return fail();
            }
            if (maintree_len_[0xE8] != 0) intel_started_ = true;
            if (!ReadLengths(br, length_len_, 0, kLzxNumSecondaryLengths)) return fail();
            length_empty_ = false;
            if (!MakeDecodeTable(length_table_, kLzxLengthMaxSymbols, kLzxLengthTableBits,
                                 length_len_)) {
              bool any = false;
              for (int k = 0; k < kLzxLengthMaxSymbols; ++k) {
                if (length_len_[static_cast<size_t>(k)]) {
                  any = true;
                  break;
                }
              }
              if (any) return fail();
              length_empty_ = true;
              length_table_.assign(
                  static_cast<size_t>(1u << kLzxLengthTableBits) + kLzxLengthMaxSymbols * 2 + 16, 0);
            }
          } else if (block_type_ == 3) {
            intel_started_ = true;
            br.bits_left = 0;
            br.bit_buffer = 0;
            if (br.pos + 12 > br.end) return fail();
            R0 = ReadLe32(&(*br.data)[br.pos]);
            R1 = ReadLe32(&(*br.data)[br.pos + 4]);
            R2 = ReadLe32(&(*br.data)[br.pos + 8]);
            br.pos += 12;
            if (R0 >= static_cast<u32>(window_size) || R1 >= static_cast<u32>(window_size) ||
                R2 >= static_cast<u32>(window_size)) {
              return fail();
            }
          } else {
            return fail();
          }
        }

        int this_run = block_remaining_;
        if (this_run > bytes_todo) this_run = bytes_todo;
        bytes_todo -= this_run;
        block_remaining_ -= this_run;
        if (block_type_ == 1 || block_type_ == 2) {
          while (this_run > 0) {
            int main_element = ReadHuffSym(br, maintree_table_, maintree_len_,
                                           kLzxMaintreeMaxSymbols, kLzxMaintreeTableBits);
            if (main_element < 0) return fail();
            if (main_element < kLzxNumChars) {
              if (window_posn >= window_size) return fail();
              window_[static_cast<size_t>(window_posn++)] = static_cast<u8>(main_element);
              --this_run;
              continue;
            }
            main_element -= kLzxNumChars;
            int match_length = main_element & kLzxNumPrimaryLengths;
            if (match_length == kLzxNumPrimaryLengths) {
              if (length_empty_) return fail();
              const int length_footer = ReadHuffSym(br, length_table_, length_len_,
                                                    kLzxLengthMaxSymbols, kLzxLengthTableBits);
              if (length_footer < 0) return fail();
              match_length += length_footer;
            }
            match_length += kLzxMinMatch;
            int match_offset = main_element >> 3;
            if (match_offset == 0) {
              match_offset = static_cast<int>(R0);
            } else if (match_offset == 1) {
              match_offset = static_cast<int>(R1);
              R1 = R0;
              R0 = static_cast<u32>(match_offset);
            } else if (match_offset == 2) {
              match_offset = static_cast<int>(R2);
              R2 = R0;
              R0 = static_cast<u32>(match_offset);
            } else {
              int extra = match_offset >= 36 ? 17 : kExtraBits[match_offset];
              // position_base[match_offset] - 2
              u32 pbase = 0;
              for (int pi = 0; pi < match_offset; ++pi) {
                pbase += (pi < 36) ? (1u << kExtraBits[pi]) : (1u << 17);
              }
              match_offset = static_cast<int>(pbase - 2);
              if (extra >= 3 && block_type_ == 2) {
                if (extra > 3) {
                  const u32 verbatim_bits = br.ReadBits(extra - 3);
                  match_offset += static_cast<int>(verbatim_bits << 3);
                }
                const int aligned_bits = ReadHuffSym(br, aligned_table_, aligned_len_,
                                                     kLzxAlignedMaxSymbols, kLzxAlignedTableBits);
                if (aligned_bits < 0) return fail();
                match_offset += aligned_bits;
              } else if (extra > 0) {
                const u32 verbatim_bits = br.ReadBits(extra);
                match_offset += static_cast<int>(verbatim_bits);
              }
              R2 = R1;
              R1 = R0;
              R0 = static_cast<u32>(match_offset);
            }
            if (match_offset < 0 || window_posn + match_length > window_size) return fail();
            int rundest = window_posn;
            const int remaining_match = match_length;
            if (match_offset > window_posn) {
              int runsrc = window_size - (match_offset - window_posn);
              for (int k = 0; k < remaining_match; ++k) {
                window_[static_cast<size_t>(rundest)] = window_[static_cast<size_t>(runsrc)];
                ++rundest;
                ++runsrc;
                if (runsrc == window_size) runsrc = 0;
                if (rundest == window_size) rundest = 0;
              }
            } else {
              int runsrc = rundest - match_offset;
              for (int k = 0; k < remaining_match; ++k) {
                window_[static_cast<size_t>(rundest)] = window_[static_cast<size_t>(runsrc)];
                ++rundest;
                ++runsrc;
              }
            }
            this_run -= match_length;
            window_posn += match_length;
          }
        } else if (block_type_ == 3) {
          const int n = this_run;
          const size_t src_pos = br.pos;
          if (src_pos + static_cast<size_t>(n) > br.end) {
            const size_t avail = br.end - src_pos;
            if (window_posn + avail <= window_.size()) {
              std::memcpy(&window_[static_cast<size_t>(window_posn)], &(*br.data)[src_pos], avail);
            }
            if (n > static_cast<int>(avail)) {
              std::memset(&window_[static_cast<size_t>(window_posn) + avail], 0,
                          static_cast<size_t>(n - static_cast<int>(avail)));
            }
            br.pos = br.end;
          } else {
            std::memcpy(&window_[static_cast<size_t>(window_posn)], &(*br.data)[src_pos],
                        static_cast<size_t>(n));
            br.pos = src_pos + static_cast<size_t>(n);
          }
          window_posn += n;
          this_run -= n;
        } else {
          return fail();
        }
        if (this_run < 0) {
          if (-this_run > block_remaining_) return fail();
          block_remaining_ -= -this_run;
        }
      }

      if ((window_posn - frame_posn) != frame_size) return fail();
      if (frame_posn + frame_size > window_size) return fail();
      const size_t chunk_start = static_cast<size_t>(frame_posn);
      std::vector<u8> chunk(window_.begin() + chunk_start, window_.begin() + chunk_start + frame_size);
      if (intel_started_ && intel_filesize_ && frame < 32768 && frame_size > 10) {
        int curpos = offset;
        const int filesize = static_cast<int>(intel_filesize_);
        const int dataend = frame_size - 10;
        int di = 0;
        while (di < dataend) {
          if (chunk[static_cast<size_t>(di)] == 0xE8) {
            const int32_t abs_off = static_cast<int32_t>(ReadLe32(&chunk[static_cast<size_t>(di + 1)]));
            if (-curpos <= abs_off && abs_off < filesize) {
              int32_t rel_off;
              if (abs_off >= 0) rel_off = abs_off - curpos;
              else rel_off = abs_off + filesize;
              WriteLe32(&chunk[static_cast<size_t>(di + 1)], static_cast<u32>(rel_off));
            }
            di += 5;
            curpos += 5;
          } else {
            ++di;
            ++curpos;
          }
        }
      }
      const int take = std::min(frame_size, out_length - out_pos);
      if (take > 0) {
        std::memcpy(&out[static_cast<size_t>(out_pos)], chunk.data(), static_cast<size_t>(take));
      }
      out_pos += take;
      offset += take;
      if (br.bits_left > 0) br.Ensure(16);
      const int rem = br.bits_left & 15;
      if (rem) br.Remove(rem);
      frame_posn += frame_size;
      ++frame;
      if (window_posn == window_size) window_posn = 0;
      if (frame_posn == window_size) frame_posn = 0;
    }
    window_posn_ = window_posn;
    frame_posn_ = frame_posn;
    frame_ = frame;
    r0_ = R0;
    r1_ = R1;
    r2_ = R2;
    return out_pos == out_length;
  }

 private:
  bool ReadLengths(LzxBitReader& br, std::vector<int>& lens, int first, int last) {
    auto& pt = pretree_len_;
    for (int x = 0; x < 20; ++x) pt[static_cast<size_t>(x)] = static_cast<int>(br.ReadBits(4));
    if (!MakeDecodeTable(pretree_table_, kLzxPretreeMaxSymbols, kLzxPretreeTableBits, pt)) {
      return false;
    }
    int x = first;
    while (x < last) {
      const int z = ReadHuffSym(br, pretree_table_, pt, kLzxPretreeMaxSymbols,
                                kLzxPretreeTableBits);
      if (z < 0) return false;
      if (z == 17) {
        const int y = static_cast<int>(br.ReadBits(4)) + 4;
        const int end = std::min(x + y, last);
        while (x < end) lens[static_cast<size_t>(x++)] = 0;
      } else if (z == 18) {
        const int y = static_cast<int>(br.ReadBits(5)) + 20;
        const int end = std::min(x + y, last);
        while (x < end) lens[static_cast<size_t>(x++)] = 0;
      } else if (z == 19) {
        const int y = static_cast<int>(br.ReadBits(1)) + 4;
        int z2 = ReadHuffSym(br, pretree_table_, pt, kLzxPretreeMaxSymbols,
                             kLzxPretreeTableBits);
        if (z2 < 0) return false;
        z2 = (lens[static_cast<size_t>(x)] - z2) % 17;
        if (z2 < 0) z2 += 17;
        const int end = std::min(x + y, last);
        while (x < end) lens[static_cast<size_t>(x++)] = z2;
      } else {
        int val = (lens[static_cast<size_t>(x)] - z) % 17;
        if (val < 0) val += 17;
        lens[static_cast<size_t>(x++)] = val;
      }
    }
    return true;
  }

  int window_bits_;
  u32 window_size_;
  int num_offsets_;
  std::vector<u8> window_;
  u32 r0_ = 1, r1_ = 1, r2_ = 1;
  bool header_read_ = false;
  int block_type_ = 0;
  int block_length_ = 0;
  int block_remaining_ = 0;
  u32 intel_filesize_ = 0;
  bool intel_started_ = false;
  int frame_ = 0;
  int frame_posn_ = 0;
  int window_posn_ = 0;
  std::vector<int> pretree_len_;
  std::vector<u16> pretree_table_;
  std::vector<int> maintree_len_;
  std::vector<u16> maintree_table_;
  std::vector<int> length_len_;
  std::vector<u16> length_table_;
  bool length_empty_ = false;
  std::vector<int> aligned_len_;
  std::vector<u16> aligned_table_;
};

bool DecompressXctd(const std::vector<u8>& in, std::vector<u8>& out) {
  if (in.size() < 16 || std::memcmp(in.data(), kXctdMagic, 4) != 0) return false;
  const u32 flags = ReadBe32(in, 12);
  const u32 segs = (flags >> 6) & 0xFFFF;
  const u32 bps_code = (flags >> 22) & 3;
  const int bits_per_size = (bps_code == 0) ? 20 : (bps_code == 1 ? 32 : 0);
  const u32 block_size = 0x8000u << ((flags >> 4) & 3);
  const int window_bits = static_cast<int>((flags & 0xF) + 15);
  const int table_bits = 20 + ((flags & 0x00C00000u) ? 12 : 0);
  const u32 table_words = (static_cast<u32>(table_bits) * segs + 31) >> 5;
  const u32 table_bytes = table_words * 4;
  if (segs == 0) {
    out.assign(in.begin() + 16, in.end());
    return true;
  }
  if (16 + table_bytes > in.size()) return false;
  std::vector<u32> sizes;
  sizes.reserve(segs);
  if (bps_code == 1) {
    for (u32 i = 0; i < segs; ++i) sizes.push_back(ReadBe32(in, 16 + i * 4));
  } else {
    u32 bits = 0, old = 0, num = 0;
    size_t pos = 16;
    for (u32 i = 0; i < segs; ++i) {
      bits = (bits + 20) & 31;
      if (bits > 0 && bits <= 20) {
        if (pos + 4 > in.size()) return false;
        num = ReadBe32(in, pos);
        pos += 4;
      } else {
        num = old;
        old = 0;
      }
      if (bits == 0) {
        sizes.push_back(num);
        old = 0;
      } else {
        const u32 low = old << bits;
        const u32 sz = (num >> (32 - bits)) | low;
        sizes.push_back(sz);
        old = num & ((1u << (32 - bits)) - 1);
      }
    }
  }
  const size_t payload_off = 16 + table_bytes;
  out.clear();
  for (u32 si = 0; si < segs; ++si) {
    const u32 usize = sizes[si];
    const size_t start = si == 0 ? payload_off : static_cast<size_t>(si) * block_size;
    const size_t end = (si + 1 == segs) ? in.size()
                                        : std::min(in.size(), static_cast<size_t>(si + 1) * block_size);
    if (start >= in.size() || end < start) return false;
    std::vector<u8> stream;
    stream.reserve(end - start);
    size_t pos = start;
    u32 covered = 0;
    while (pos < end && covered < usize) {
      u32 dst = 0, src = 0;
      if (in[pos] == 0xFF) {
        if (pos + 5 > end) return false;
        dst = (static_cast<u32>(in[pos + 1]) << 8) | in[pos + 2];
        src = (static_cast<u32>(in[pos + 3]) << 8) | in[pos + 4];
        pos += 5;
      } else {
        if (pos + 2 > end) return false;
        dst = 0x8000;
        src = (static_cast<u32>(in[pos]) << 8) | in[pos + 1];
        pos += 2;
      }
      if (src == 0 || pos + src > end) return false;
      stream.insert(stream.end(), in.begin() + pos, in.begin() + pos + src);
      pos += src;
      covered += dst;
    }
    if (stream.empty()) return false;
    LzxDecoder decoder(window_bits);
    std::vector<u8> seg_out;
    if (!decoder.Decompress(stream, static_cast<int>(usize), seg_out)) return false;
    out.insert(out.end(), seg_out.begin(), seg_out.end());
  }
  return true;
}

// ---------------------------------------------------------------------------
// Asura archive helpers
// ---------------------------------------------------------------------------

bool ReadFileBytes(const std::filesystem::path& path, std::vector<u8>& out) {
  std::ifstream in(path, std::ios::binary);
  if (!in) return false;
  in.seekg(0, std::ios::end);
  const std::streamoff len = in.tellg();
  if (len < 0) return false;
  in.seekg(0, std::ios::beg);
  out.resize(static_cast<size_t>(len));
  if (len > 0 && !in.read(reinterpret_cast<char*>(out.data()), len)) return false;
  return true;
}

struct RawChunk {
  size_t old_pos = 0;
  std::vector<u8> raw;
};

bool ParseRawChunks(const std::vector<u8>& data, std::vector<RawChunk>& chunks,
                    std::vector<u8>& tail) {
  if (data.size() < 8 || std::memcmp(data.data(), "Asura   ", 8) != 0) return false;
  size_t pos = 8;
  while (pos + 4 <= data.size()) {
    if (data[pos] == 0 && data[pos + 1] == 0 && data[pos + 2] == 0 && data[pos + 3] == 0) break;
    if (pos + 16 > data.size()) return false;
    const u32 size = ReadBe32(data, pos + 4);
    if (size < 16 || pos + size > data.size()) return false;
    RawChunk c;
    c.old_pos = pos;
    c.raw.assign(data.begin() + pos, data.begin() + pos + size);
    chunks.push_back(std::move(c));
    pos += size;
  }
  tail.assign(data.begin() + pos, data.end());
  return true;
}

size_t DataStartRelative(const std::vector<u8>& body, size_t h) {
  const size_t tag = h + 8;
  if (tag + 4 > body.size() || ReadBe32(body, tag) != 0x15) return 0;
  size_t p = tag + 4;
  while (p < body.size() && body[p] != 0) ++p;
  if (p >= body.size()) return 0;
  size_t rel = 12 + (p - (tag + 4)) + 1;
  rel = (rel + 3) & ~static_cast<size_t>(3);
  return rel;
}

// Finds a widget header (type position) by exact widget name pattern after `from`.
size_t FindWidget(const std::vector<u8>& body, const char* name, size_t from = 0) {
  const size_t nlen = std::strlen(name);
  for (size_t i = from; i + 12 + nlen <= body.size(); ++i) {
    if (body[i] == 0 && body[i + 1] == 0 && body[i + 2] == 0 && body[i + 3] == 0x15 &&
        std::memcmp(&body[i + 4], name, nlen) == 0 && body[i + 4 + nlen] == 0) {
      // tag position i; header starts at i-8
      const size_t h = i - 8;
      if (h <= body.size() && h >= from) return h;
    }
  }
  return static_cast<size_t>(-1);
}

std::vector<u8> BuildWidget(u32 type, u32 style, const std::string& name,
                            const std::vector<u8>& data,
                            const std::vector<std::vector<u8>>& children) {
  std::vector<u8> out;
  AppendBe32(out, type);
  AppendBe32(out, style);
  AppendBe32(out, 0x15);
  out.insert(out.end(), name.begin(), name.end());
  out.push_back(0);
  // string starts at header offset 12; pad to relative 4-byte boundary
  const size_t rel = 12 + name.size() + 1;
  const size_t pad = (4 - (rel % 4)) % 4;
  out.insert(out.end(), pad, 0);
  out.insert(out.end(), data.begin(), data.end());
  AppendBe32(out, static_cast<u32>(children.size()));
  for (const auto& c : children) out.insert(out.end(), c.begin(), c.end());
  return out;
}

bool FindChunkContaining(const std::vector<RawChunk>& chunks, const char* marker,
                         size_t& index, size_t& marker_pos) {
  for (size_t i = 0; i < chunks.size(); ++i) {
    if (chunks[i].raw.size() < 16) continue;
    const auto& raw = chunks[i].raw;
    // UIMP chunks are stored with the raw id bytes reversed ("PMIU" on disk).
    if (std::memcmp(raw.data(), "PMIU", 4) != 0) continue;
    auto it = std::search(raw.begin() + 16, raw.end(), marker, marker + std::strlen(marker));
    if (it != raw.end()) {
      index = i;
      marker_pos = static_cast<size_t>(it - raw.begin());
      return true;
    }
  }
  return false;
}

bool PatchFrontEndGui(const std::vector<u8>& raw_in, std::vector<u8>& out) {
  std::vector<u8> input;
  if (raw_in.size() >= 4 && std::memcmp(raw_in.data(), kXctdMagic, 4) == 0) {
    if (!DecompressXctd(raw_in, input)) {
      REXLOG_WARN("mods: could not decompress Front_End.guiBE");
      return false;
    }
  } else {
    input = raw_in;
  }

  std::vector<RawChunk> chunks;
  std::vector<u8> tail;
  if (!ParseRawChunks(input, chunks, tail)) {
    REXLOG_WARN("mods: Front_End.guiBE is not an Asura archive");
    return false;
  }

  size_t target_idx = static_cast<size_t>(-1);
  size_t marker_pos = 0;
  if (!FindChunkContaining(chunks, "FE_main_menu", target_idx, marker_pos)) {
    REXLOG_WARN("mods: FE_main_menu page not found in Front_End.guiBE");
    return false;
  }
  std::vector<u8> raw = chunks[target_idx].raw;
  if (raw.size() < 16) return false;
  const std::vector<u8> body_orig(raw.begin() + 16, raw.end());

  constexpr u32 kNewQuitId = 0x51474954u;
  constexpr u32 kNewImageId = 0x51474955u;
  constexpr u32 kNewTextId = 0x51474956u;
  constexpr u32 kNewInfoId = 0x51474957u;
  constexpr u32 kPauseQuitKey = 0xb2da9e44u;  // S_PAUSE_QUIT -> "Quit Game"
  const char* kCallback = "PdcProtour.MainMenu.OnQuitGamePressedX";
  if (std::strlen(kCallback) != 38) return false;

  const size_t h_opt = FindWidget(body_orig, "Button_Options");
  const size_t h_exh = FindWidget(body_orig, "Button_Exhibition");
  const size_t h_insert = FindWidget(body_orig, "text_info_exhibition");
  const size_t h_text_online = FindWidget(body_orig, "360");
  const size_t h_info_options = FindWidget(body_orig, "text_info_options");
  const size_t h_info_online = FindWidget(body_orig, "text_info_online");
  const size_t h_title_left = FindWidget(body_orig, "MenuTitle_Left");
  if (h_opt == static_cast<size_t>(-1) || h_exh == static_cast<size_t>(-1) ||
      h_insert == static_cast<size_t>(-1) || h_text_online == static_cast<size_t>(-1) ||
      h_info_options == static_cast<size_t>(-1) || h_info_online == static_cast<size_t>(-1) ||
      h_title_left == static_cast<size_t>(-1) || h_title_left < 4 ||
      h_insert >= body_orig.size() || h_opt >= h_insert || h_exh >= body_orig.size() ||
      h_info_options >= h_info_online || h_text_online >= h_opt ||
      h_text_online + 12 >= body_orig.size() || h_info_online >= body_orig.size()) {
    REXLOG_WARN(
        "mods: unexpected FE_main_menu layout in Front_End.guiBE "
        "(body={} opt={} exh={} insert={} text_online={} info_opt={} info_online={} title={})",
        body_orig.size(), h_opt, h_exh, h_insert, h_text_online, h_info_options, h_info_online,
        h_title_left);
    return false;
  }

  const size_t ds_opt = h_opt + DataStartRelative(body_orig, h_opt);
  const size_t ds_exh = h_exh + DataStartRelative(body_orig, h_exh);
  if (ds_opt + 127 > body_orig.size() || ds_exh + 123 > body_orig.size()) return false;
  const size_t h_img = FindWidget(body_orig, "Image_1", h_opt + 12);
  const size_t h_txt_opt = FindWidget(body_orig, "Text", h_img == static_cast<size_t>(-1) ? h_opt : h_img + 1);
  if (h_img == static_cast<size_t>(-1) || h_txt_opt == static_cast<size_t>(-1) ||
      !(h_opt < h_img && h_img < h_txt_opt && h_txt_opt < h_insert)) {
    REXLOG_WARN("mods: FE_main_menu options subtree layout changed");
    return false;
  }

  // Button_Options data (153 bytes).
  std::vector<u8> btn_data(body_orig.begin() + ds_opt, body_orig.begin() + ds_opt + 153);
  WriteBe32(btn_data, 32, kNewQuitId);
  auto put_float = [&](size_t off, float value) {
    const u32 bits = [&] {
      u32 b = 0;
      std::memcpy(&b, &value, sizeof(b));
      return b;
    }();
    WriteBe32(btn_data, off, bits);
  };
  put_float(16, 102.0f);
  put_float(20, 564.0f);
  put_float(24, 445.0f);
  put_float(28, 476.0f);
  WriteBe32(btn_data, 119, 0x4356ad3bu);  // prev = Options
  WriteBe32(btn_data, 123, 0x65ec8e12u);  // next = Exhibition

  // Image_1 child: copy raw Options image widget and patch its unique widget id.
  std::vector<u8> img_rec(body_orig.begin() + h_img, body_orig.begin() + h_txt_opt);
  const size_t img_rel = DataStartRelative(body_orig, h_img);
  if (img_rel == 0 || img_rel + 36 > img_rec.size()) return false;
  WriteBe32(img_rec, img_rel + 32, kNewImageId);

  // Text child built from the Online menu button's callback text record ("360"), patched
  // to the Quit label and our registered callback name.
  const size_t ds_online_text = h_text_online + DataStartRelative(body_orig, h_text_online);
  if (ds_online_text + 4 > h_opt) return false;
  const size_t online_text_len = (h_opt - 4) - ds_online_text;
  if (online_text_len < 267) {
    REXLOG_WARN("mods: unexpected online callback text record ({} bytes)", online_text_len);
    return false;
  }
  std::vector<u8> text_data(body_orig.begin() + ds_online_text,
                            body_orig.begin() + ds_online_text + online_text_len);
  WriteBe32(text_data, 32, kNewTextId);
  WriteBe32(text_data, 160, kPauseQuitKey);
  if (std::memcmp(&text_data[229], "Frontend.MainMenu.OnMultiplayerPressed",
                  std::strlen(kCallback)) != 0) {
    REXLOG_WARN("mods: unexpected online callback string at text record offset 229");
    return false;
  }
  std::memcpy(&text_data[229], kCallback, std::strlen(kCallback));
  text_data[267] = 0;
  std::vector<u8> text_rec = BuildWidget(11, 1002, "Text", text_data, {});

  std::vector<u8> new_button =
      BuildWidget(5, 2001, "Button_Quit", btn_data, {img_rec, text_rec});

  // ActiveWidget info text for the new button id.
  const size_t ds_info = h_info_options + DataStartRelative(body_orig, h_info_options);
  if (ds_info + 4 > h_info_online) return false;
  const size_t info_len = (h_info_online - 4) - ds_info;
  if (info_len < 209) return false;
  std::vector<u8> info_data(body_orig.begin() + ds_info, body_orig.begin() + ds_info + info_len);
  WriteBe32(info_data, 32, kNewInfoId);
  char id_str[32];
  std::snprintf(id_str, sizeof(id_str), "%u", kNewQuitId);
  if (std::strlen(id_str) != 10 || std::memcmp(&info_data[120], "1129753915", 10) != 0) {
    REXLOG_WARN("mods: unexpected ActiveWidget id layout in info text record");
    return false;
  }
  std::memcpy(&info_data[120], id_str, 10);
  WriteBe32(info_data, 176, kPauseQuitKey);
  std::vector<u8> new_info = BuildWidget(11, 1002, "text_info_quit", info_data, {});

  // Update the focus chain: Options.next -> Quit, Exhibition.prev -> Quit.
  std::vector<u8> body = body_orig;
  WriteBe32(body, ds_opt + 123, kNewQuitId);
  WriteBe32(body, ds_exh + 119, kNewQuitId);

  std::vector<u8> new_body;
  new_body.reserve(body.size() + new_button.size() + new_info.size());
  new_body.insert(new_body.end(), body.begin(), body.begin() + h_insert);
  new_body.insert(new_body.end(), new_button.begin(), new_button.end());
  new_body.insert(new_body.end(), new_info.begin(), new_info.end());
  new_body.insert(new_body.end(), body.begin() + h_insert, body.end());

  // Root child count sits immediately before the first root child (MenuTitle_Left).
  const size_t root_cc_pos = h_title_left - 4;
  const u32 root_cc = ReadBe32(body, root_cc_pos);
  if (root_cc != 28) {
    REXLOG_WARN("mods: unexpected FE_main_menu root child count {}", root_cc);
    return false;
  }
  WriteBe32(new_body, root_cc_pos, root_cc + 2);

  const u32 old_major = ReadBe32(raw, 8);
  const u32 old_minor = ReadBe32(raw, 12);
  std::vector<u8> new_raw(raw.begin(), raw.begin() + 4);
  AppendBe32(new_raw, static_cast<u32>(16 + new_body.size()));
  AppendBe32(new_raw, old_major);
  AppendBe32(new_raw, old_minor);
  new_raw.insert(new_raw.end(), new_body.begin(), new_body.end());

  // Compute new chunk offsets, write chunks, update RSFL target offsets.
  std::vector<size_t> old_to_new(chunks.size(), 0);
  size_t cursor = 8;
  for (size_t i = 0; i < chunks.size(); ++i) {
    old_to_new[i] = cursor;
    cursor += (i == target_idx) ? new_raw.size() : chunks[i].raw.size();
  }
  auto map_old_offset = [&](size_t old_pos) -> size_t {
    for (size_t i = 0; i < chunks.size(); ++i) {
      if (chunks[i].old_pos == old_pos) return old_to_new[i];
    }
    return static_cast<size_t>(-1);
  };

  out.clear();
  out.reserve(cursor + tail.size());
  const char magic[8] = {'A', 's', 'u', 'r', 'a', ' ', ' ', ' '};
  out.insert(out.end(), magic, magic + 8);
  for (size_t i = 0; i < chunks.size(); ++i) {
    std::vector<u8> nr = (i == target_idx) ? new_raw : chunks[i].raw;
    if (nr.size() >= 16 && std::memcmp(nr.data(), "LFSR", 4) == 0) {
      // RSFL body entries: count BE, then repeat(name cstr aligned within entry, 12 LE bytes).
      const u8* body_ptr = nr.data() + 16;
      const size_t body_size = nr.size() - 16;
      if (body_size >= 4) {
        const u32 count = ReadBe32(nr, 16);
        size_t p = 4;
        for (u32 e = 0; e < count; ++e) {
          const size_t name_start = p;
          while (p < body_size && body_ptr[p] != 0) ++p;
          if (p >= body_size) break;
          ++p;
          while ((p - name_start) % 4 != 0) ++p;
          if (p + 12 > body_size) break;
          const u32 stored = ReadLe32(body_ptr + p);
          const size_t old_target = static_cast<size_t>(stored) + nr.size();
          const size_t mapped = map_old_offset(old_target);
          if (mapped != static_cast<size_t>(-1) && mapped + 0 != old_target) {
            WriteLe32(&nr[16 + p], static_cast<u32>(mapped - nr.size()));
          }
          p += 12;
        }
      }
    }
    out.insert(out.end(), nr.begin(), nr.end());
  }
  out.insert(out.end(), tail.begin(), tail.end());
  return true;
}

}  // namespace

bool DecompressAssetIfXctd(const std::vector<std::uint8_t>& in,
                           std::vector<std::uint8_t>& out) {
  if (in.size() >= 4 && std::memcmp(in.data(), kXctdMagic, 4) == 0) {
    return DecompressXctd(in, out);
  }
  out = in;
  return true;
}

bool GenerateGuiOverlay(const std::filesystem::path& game_root,
                        const std::filesystem::path& overlay_root) {
  std::error_code ec;
  const std::vector<std::filesystem::path> candidates = {
      game_root / "GUIMenu" / "Front_End.guiBE",
      game_root / "assets" / "GUIMenu" / "Front_End.guiBE",
  };
  for (const auto& src : candidates) {
    if (!std::filesystem::is_regular_file(src, ec)) continue;
    std::vector<u8> raw;
    if (!ReadFileBytes(src, raw)) continue;
    std::vector<u8> patched;
    if (!PatchFrontEndGui(raw, patched)) {
      REXLOG_WARN("mods: could not generate GUI overlay from '{}'", src.string());
      return false;
    }
    const std::filesystem::path dst_dir = overlay_root / "GUIMenu";
    std::filesystem::create_directories(dst_dir, ec);
    const std::filesystem::path dst = dst_dir / "Front_End.guiBE";
    std::vector<u8> existing;
    if (std::filesystem::is_regular_file(dst, ec) && ReadFileBytes(dst, existing) &&
        existing.size() == patched.size() &&
        std::memcmp(existing.data(), patched.data(), patched.size()) == 0) {
      REXLOG_INFO("mods: generated GUI overlay is up to date ({})", dst.string());
      return true;
    }
    std::ofstream out(dst, std::ios::binary | std::ios::trunc);
    if (!out) {
      REXLOG_WARN("mods: could not write GUI overlay '{}'", dst.string());
      return false;
    }
    out.write(reinterpret_cast<const char*>(patched.data()),
              static_cast<std::streamsize>(patched.size()));
    REXLOG_INFO("mods: generated GUI overlay (Quit Game menu row) from '{}'", src.string());
    return true;
  }
  return false;
}
