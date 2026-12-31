// Copyright (C) 2026 half144 and PS5 React contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// Additional attribution term: see LICENSE-ATTRIBUTION.
#pragma once
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

// What a disk image holds at its root, read from its own directories: a few small reads, whatever its size.
// ShadowMountPlus takes the filesystem from the extension and wants the game's files at the image's root, so
// both must be right before an image is worth handing over. Every number comes from an untrusted file: each is
// checked, and whatever does not add up reads as unknown, never as an answer.
namespace image_layout {
// False when the range is not in the file or cannot be read.
using Read = std::function<bool(std::uint64_t offset, void* out, std::size_t size)>;

// `game`: 'yes' (sce_sys/param.json or param.sfo is at the root, or a container holds an image), 'no' (the root
// was read whole and has neither) or empty (not known). `unit`: the filesystem's smallest allocation in bytes.
struct Layout { std::string kind, game; std::uint32_t unit = 0; };

namespace detail {
struct Entry { std::string name; std::uint64_t node = 0, bytes = 0; bool folder = false, contiguous = false; };
using Entries = std::vector<Entry>;
constexpr std::size_t max_folder = 1024 * 1024;

inline std::uint64_t le(const std::vector<unsigned char>& data, std::size_t at, unsigned count) {
  std::uint64_t value = 0;
  if (at > data.size() || count > data.size() - at) return 0;
  for (unsigned i = count; i--;) value = value << 8 | data[at + i];
  return value;
}
inline bool power(std::uint64_t value, std::uint64_t low, std::uint64_t high) {
  return value >= low && value <= high && !(value & (value - 1));
}
inline std::string lower(std::string text) {
  for (char& c : text) if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
  return text;
}
// `offset` + `block` * `size` without wrapping; past any file when it would.
inline std::uint64_t at(std::uint64_t block, std::uint64_t size, std::uint64_t offset = 0) {
  return size && block > (INT64_MAX - offset) / size ? INT64_MAX : block * size + offset;
}

struct Ufs2 {
  const Read& read;
  std::uint64_t fragment = 0, block = 0, inodes = 0, group = 0, table = 0;
  bool open(std::uint64_t superblock) {
    std::vector<unsigned char> sb(1376);
    if (!read(superblock, sb.data(), sb.size())) return false;
    table = le(sb, 16, 4); block = le(sb, 48, 4); fragment = le(sb, 52, 4); inodes = le(sb, 184, 4); group = le(sb, 188, 4);
    return power(fragment, 512, 65536) && power(block, 4096, 65536) && block >= fragment && inodes && group && table;
  }
  bool list(const Entry& folder, Entries& out) const {
    std::vector<unsigned char> node(256);
    const auto where = folder.node / inodes * group + table;
    if (!read(at(where, fragment, folder.node % inodes * 256), node.data(), node.size())) return false;
    const auto size = le(node, 16, 8);
    // A folder past its direct blocks is far larger than a game's root.
    if ((le(node, 0, 2) & 0170000) != 0040000 || !size || size > 12 * block || size > max_folder) return false;
    std::vector<unsigned char> data(size);
    for (std::uint64_t done = 0; done < size; done += block) {
      const auto pointer = le(node, 112 + done / block * 8, 8);
      if (!pointer || !read(at(pointer, fragment), data.data() + done, std::min(block, size - done))) return false;
    }
    for (std::size_t p = 0; p < data.size();) {
      const auto length = le(data, p + 4, 2), name = le(data, p + 7, 1);
      if (length < 8 || length % 4 || length > data.size() - p || name > length - 8) return false;
      if (le(data, p, 4)) out.push_back({std::string(reinterpret_cast<const char*>(data.data() + p + 8), name), le(data, p, 4), 0, data[p + 6] == 4});
      p += length;
    }
    return true;
  }
};

struct ExFat {
  const Read& read;
  std::uint64_t sector = 0, cluster = 0, fat = 0, heap = 0, count = 0, root = 0;
  bool open() {
    std::vector<unsigned char> boot(512);
    if (!read(0, boot.data(), boot.size()) || boot[108] < 9 || boot[108] > 12 || boot[109] > 25 - boot[108]) return false;
    sector = 1ULL << boot[108]; cluster = sector << boot[109];
    fat = le(boot, 80, 4) * sector; heap = le(boot, 88, 4) * sector; count = le(boot, 92, 4); root = le(boot, 96, 4);
    return fat && heap && root >= 2;
  }
  bool list(const Entry& folder, Entries& out) const {
    std::vector<unsigned char> data;
    const auto wanted = folder.bytes ? std::min<std::uint64_t>(folder.bytes, max_folder) : max_folder;
    bool ended = false;
    // The folder ends at its first unused entry: a cluster may be 32 MiB, so it is read in small pieces.
    for (std::uint64_t node = folder.node; !ended && data.size() < wanted;) {
      if (node < 2 || node - 2 >= count) return false;
      for (std::uint64_t piece = 0; !ended && piece < cluster && data.size() < wanted; piece += 4096) {
        const auto start = data.size(), size = static_cast<std::size_t>(std::min<std::uint64_t>(4096, cluster - piece));
        data.resize(start + size);
        if (!read(at(node - 2, cluster, heap + piece), data.data() + start, size)) return false;
        for (auto p = start; p < data.size() && !ended; p += 32) ended = !data[p];
      }
      if (folder.contiguous) { ++node; continue; }
      if (ended) break;
      std::vector<unsigned char> next(4);
      if (!read(fat + node * 4, next.data(), 4)) return false;
      node = le(next, 0, 4);
      if (node >= 0xFFFFFFF8) ended = true;
    }
    if (!ended && data.size() >= max_folder) return false;
    for (std::size_t p = 0; p + 32 <= data.size() && data[p]; p += 32) {
      if (data[p] != 0x85) continue;
      const std::size_t extra = data[p + 1];
      if (extra < 2 || (extra + 1) * 32 > data.size() - p || data[p + 32] != 0xC0) return false;
      Entry entry;
      entry.folder = data[p + 4] & 0x10; entry.contiguous = data[p + 33] & 2;
      entry.node = le(data, p + 32 + 20, 4); entry.bytes = le(data, p + 32 + 24, 8);
      const std::size_t length = data[p + 35];
      for (std::size_t i = 0; i < length && i / 15 + 2 <= extra; ++i) {
        const auto unit = le(data, p + (i / 15 + 2) * 32 + 2 + i % 15 * 2, 2);
        entry.name.push_back(unit < 128 ? static_cast<char>(unit) : '?');
      }
      out.push_back(std::move(entry));
      p += extra * 32;
    }
    return true;
  }
};

// PFS with 32-bit inodes: the plain one image makers write, and the signed one inside a package, which `read`
// must have decrypted already. Others read as unknown.
struct Pfs {
  const Read& read;
  // Whether `read` gives an encrypted image's plain bytes.
  bool decrypted = false;
  std::uint64_t block = 0, inodes = 0;
  bool is_signed = false;
  struct Node { bool folder = false, compressed = false; std::uint64_t size = 0; std::vector<unsigned char> raw; };
  bool open(std::uint64_t& root) {
    std::vector<unsigned char> head(0x50);
    if (!read(0, head.data(), head.size())) return false;
    block = le(head, 0x20, 4); inodes = le(head, 0x30, 8);
    const auto mode = le(head, 0x1C, 2);
    is_signed = mode & 1;
    if ((mode & 2) || ((mode & 4) && !decrypted) || !power(block, 4096, 1 << 20)) return false;
    Entries top;
    if (!list({"", le(head, 0x48, 8)}, top)) return false;
    for (const auto& entry : top) if (entry.name == "uroot") { root = entry.node; return true; }
    return false;
  }
  bool node(std::uint64_t number, Node& out) const {
    // A signed inode carries a 32-byte signature before each block number.
    const std::size_t size = is_signed ? 0x2C8 : 0xA8;
    if (number >= inodes) return false;
    // Inodes do not cross blocks.
    const auto each = block / size;
    out.raw.resize(size);
    if (!read(at(1 + number / each, block, number % each * size), out.raw.data(), size)) return false;
    const auto mode = le(out.raw, 0, 2) & 0170000;
    out.folder = mode == 0040000; out.compressed = le(out.raw, 4, 4) & 1; out.size = le(out.raw, 8, 8);
    return out.folder || mode == 0100000;
  }
  // The image's block holding block `index` of a file; 0 when it cannot be told. `link` keeps the last
  // indirect block read, at each of the two depths.
  struct Links { std::uint64_t from[2] = {}; std::vector<unsigned char> data[2]; };
  std::uint64_t place(const Node& node, std::uint64_t index, Links& links) const {
    const std::size_t stride = is_signed ? 36 : 4, skip = stride - 4;
    const auto pointer = [&](std::uint64_t i) { return le(node.raw, 100 + i * stride + skip, 4); };
    const auto first = pointer(0);
    // -1: the file goes on where it was.
    if (!index || pointer(1) == 0xFFFFFFFF) return first ? first + index : 0;
    if (index < 12) return pointer(index);
    const auto follow = [&](std::uint64_t from, std::uint64_t i, int depth) -> std::uint64_t {
      if (!from || from == 0xFFFFFFFF) return 0;
      if (links.from[depth] != from || links.data[depth].empty()) {
        links.data[depth].resize(block);
        links.from[depth] = 0;
        if (!read(at(from, block), links.data[depth].data(), block)) return 0;
        links.from[depth] = from;
      }
      return le(links.data[depth], i * stride + skip, 4);
    };
    const auto each = block / stride;
    index -= 12;
    if (index < each) return follow(pointer(12), index, 0);
    index -= each;
    return index / each < each ? follow(follow(pointer(13), index / each, 1), index % each, 0) : 0;
  }
  bool list(const Entry& folder, Entries& out) const {
    Node found;
    if (!node(folder.node, found) || !found.folder || !found.size || found.size > max_folder) return false;
    const auto size = found.size;
    std::vector<unsigned char> data(size);
    Links links;
    for (std::uint64_t done = 0; done < size; done += block) {
      const auto pointer = place(found, done / block, links);
      if (!pointer || !read(at(pointer, block), data.data() + done, std::min(block, size - done))) return false;
    }
    // Entries do not cross blocks; the rest of a block is zeros.
    for (std::uint64_t start = 0; start < size; start += block)
      for (auto p = start; p + 16 <= std::min(start + block, size);) {
        const auto name = le(data, p + 8, 4), length = le(data, p + 12, 4);
        if (!length) break;
        if (length < 16 || length > std::min(start + block, size) - p || name > length - 16) return false;
        out.push_back({std::string(reinterpret_cast<const char*>(data.data() + p + 16), name), le(data, p, 4), 0, le(data, p + 4, 4) == 3});
        p += length;
      }
    return true;
  }
};

// Whether the folder `root` holds sce_sys/param.json or param.sfo; empty when that cannot be told. An empty
// root is a hole in a file still downloading, or a reader's mistake.
template <class Files>
std::string game(const Files& files, const Entry& root, Entries& found) {
  if (!files.list(root, found)) return {};
  bool any = false;
  for (const auto& entry : found) {
    if (entry.name == "." || entry.name == "..") continue;
    any = true;
    if (!entry.folder || lower(entry.name) != "sce_sys") continue;
    Entries inside;
    if (!files.list(entry, inside)) return {};
    for (const auto& file : inside) if (const auto name = lower(file.name); !file.folder && (name == "param.json" || name == "param.sfo")) return "yes";
    return "no";
  }
  return any ? "no" : "";
}
inline bool image_name(const std::string& name) {
  const auto text = lower(name);
  for (const std::string_view extension : {".exfat", ".ffpkg", ".ffpfs"}) if (text.ends_with(extension)) return true;
  return false;
}
}

// The image at the start of `read`'s file, or an empty kind for anything else.
inline Layout inspect(const Read& read) {
  using namespace detail;
  std::vector<unsigned char> head(16), magic(4);
  if (!read(0, head.data(), head.size())) return {};
  // PFS: version 1 (PS4) or 2 (PS5), then a magic whose value is the decimal number 20130315.
  if ((le(head, 0, 8) == 1 || le(head, 0, 8) == 2) && le(head, 8, 8) == 20130315) {
    Pfs pfs{read};
    std::uint64_t root = 0;
    if (!pfs.open(root)) return {"ffpfsc", {}, 0};
    Entries found;
    const bool loose = game(pfs, {"", root}, found) == "yes";
    if (loose) return {"ffpfs", "yes", static_cast<std::uint32_t>(pfs.block)};
    const bool nested = std::any_of(found.begin(), found.end(), [](const Entry& entry) { return !entry.folder && image_name(entry.name); });
    return {"ffpfsc", nested ? "yes" : "", static_cast<std::uint32_t>(pfs.block)};
  }
  if (!std::memcmp(head.data() + 3, "EXFAT   ", 8) && read(510, magic.data(), 2) && magic[0] == 0x55 && magic[1] == 0xAA) {
    ExFat fat{read};
    if (!fat.open()) return {"exfat", {}, 0};
    Entries found;
    const auto held = game(fat, {"", fat.root}, found);
    return {"exfat", held, static_cast<std::uint32_t>(fat.cluster)};
  }
  // UFS2 keeps its superblock at 64 KiB; the kernel looks at these others too. fs_magic is 1372 bytes in.
  for (const std::uint64_t superblock : {65536, 8192, 0, 262144}) {
    if (!read(superblock + 1372, magic.data(), 4)) continue;
    // Written on a big-endian machine: the same filesystem, whose folders this does not read.
    if (le(magic, 0, 4) == 0x19015419) return {"ffpkg", {}, 0};
    if (le(magic, 0, 4) != 0x19540119) continue;
    Ufs2 ufs{read};
    if (!ufs.open(superblock)) return {"ffpkg", {}, 0};
    Entries found;
    const auto held = game(ufs, {"", 2}, found);
    return {"ffpkg", held, static_cast<std::uint32_t>(ufs.fragment)};
  }
  return {};
}
}
