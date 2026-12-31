// Copyright (C) 2026 half144 and PS5 React contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// Additional attribution term: see LICENSE-ATTRIBUTION.
// The formats are described by LibOrbisPkg (LGPL-3.0, maxton) and psdevwiki; no code is taken from either.
#include "fake_package.hpp"
#include "image_layout.hpp"
#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <zlib.h>
#include <array>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <memory>
#include <sys/stat.h>
#include <unistd.h>

namespace fake_package {
namespace {
using image_layout::Read;
using image_layout::detail::Entries;
using image_layout::detail::Entry;
using image_layout::detail::Pfs;
using Bytes = std::vector<unsigned char>;
using Key = std::array<unsigned char, 32>;

constexpr std::size_t sector = 0x1000;
constexpr std::uint32_t max_entries = 4096;
constexpr std::size_t max_entry_bytes = 256 * 1024 * 1024, max_depth = 32, max_files = 1'000'000;

// The app is built without exceptions: every step gives why it failed, or an empty string.
using Failure = std::string;

std::uint64_t be(const Bytes& data, std::size_t at, unsigned count) {
  std::uint64_t value = 0;
  if (at > data.size() || count > data.size() - at) return 0;
  for (unsigned i = 0; i < count; ++i) value = value << 8 | data[at + i];
  return value;
}
using image_layout::detail::le;

Key sha256(const Bytes& data) {
  Key out{};
  unsigned size = 0;
  EVP_Digest(data.data(), data.size(), out.data(), &size, EVP_sha256(), nullptr);
  return out;
}
Key hmac(const Key& key, const Bytes& data) {
  Key out{};
  unsigned size = 0;
  HMAC(EVP_sha256(), key.data(), key.size(), data.data(), data.size(), out.data(), &size);
  return out;
}

// The key of a package's image: SHA-256 over SHA-256(index 1), SHA-256(content ID padded to 48) and the passcode.
Key image_key(const std::string& content_id) {
  Bytes id(content_id.begin(), content_id.end());
  id.resize(48);
  Bytes all;
  for (const auto& part : {sha256({0, 0, 0, 1}), sha256(id)}) all.insert(all.end(), part.begin(), part.end());
  all.insert(all.end(), 32, '0');
  return sha256(all);
}

// The outer image, decrypted as it is read: AES-128-XTS over 4096-byte sectors, numbered from the image's start.
// Its first block, the header, is plain.
class Decrypted {
public:
  Decrypted(const Read& file, std::uint64_t base, std::uint64_t size) : file_(file), base_(base), size_(size) {}
  ~Decrypted() { EVP_CIPHER_CTX_free(cipher_); }
  Decrypted(const Decrypted&) = delete;
  Decrypted& operator=(const Decrypted&) = delete;
  bool key(const Key& image, const Bytes& seed, bool newer, std::uint64_t first) {
    Bytes data{1, 0, 0, 0};
    data.insert(data.end(), seed.begin(), seed.end());
    const auto both = hmac(newer ? hmac(image, seed) : image, data);
    // OpenSSL takes the data key, then the tweak key; the format has them the other way round.
    std::copy(both.begin() + 16, both.end(), keys_.begin());
    std::copy(both.begin(), both.begin() + 16, keys_.begin() + 16);
    plain_ = first;
    cipher_ = EVP_CIPHER_CTX_new();
    return cipher_ && EVP_DecryptInit_ex(cipher_, EVP_aes_128_xts(), nullptr, keys_.data(), nullptr);
  }
  bool read(std::uint64_t offset, void* out, std::size_t size) {
    if (offset > size_ || size > size_ - offset) return false;
    if (!cipher_) return file_(base_ + offset, out, size);
    auto* target = static_cast<unsigned char*>(out);
    while (size) {
      const auto start = offset % sector;
      // Whole sectors go straight to the caller; the ends of a range through `edge_`.
      const auto whole = start ? 0 : size / sector * sector;
      const auto taken = whole ? whole : std::min<std::size_t>(size, sector - start);
      auto* place = whole ? target : edge_.data();
      const auto count = whole ? whole : sector;
      if (offset - start + count > size_ || !file_(base_ + offset - start, place, count) || !open(place, (offset - start) / sector, count)) return false;
      if (!whole) std::memcpy(target, edge_.data() + start, taken);
      target += taken; offset += taken; size -= taken;
    }
    return true;
  }

private:
  bool open(unsigned char* data, std::uint64_t number, std::size_t size) {
    for (std::size_t done = 0; done < size; done += sector, ++number) {
      if (number * sector < plain_) continue;
      std::array<unsigned char, 16> tweak{};
      for (int i = 0; i < 8; ++i) tweak[i] = static_cast<unsigned char>(number >> (8 * i));
      int written = 0;
      if (!EVP_DecryptInit_ex(cipher_, nullptr, nullptr, nullptr, tweak.data()) ||
          !EVP_DecryptUpdate(cipher_, data + done, &written, data + done, sector) || written != static_cast<int>(sector)) return false;
    }
    return true;
  }
  const Read& file_;
  std::uint64_t base_, size_, plain_ = 0;
  std::array<unsigned char, 32> keys_{};
  std::array<unsigned char, sector> edge_{};
  EVP_CIPHER_CTX* cipher_ = nullptr;
};

// One file of an image as bytes at an offset.
class Stream {
public:
  Stream(const Pfs& pfs, Pfs::Node node) : pfs_(pfs), node_(std::move(node)) {}
  std::uint64_t size() const { return node_.size; }
  bool read(std::uint64_t offset, void* out, std::size_t size) {
    if (offset > node_.size || size > node_.size - offset) return false;
    auto* target = static_cast<unsigned char*>(out);
    while (size) {
      const auto start = offset % pfs_.block;
      const auto taken = static_cast<std::size_t>(std::min<std::uint64_t>(size, pfs_.block - start));
      const auto block = pfs_.place(node_, offset / pfs_.block, links_);
      if (!block || !pfs_.read(image_layout::detail::at(block, pfs_.block, start), target, taken)) return false;
      target += taken; offset += taken; size -= taken;
    }
    return true;
  }

private:
  const Pfs& pfs_;
  Pfs::Node node_;
  Pfs::Links links_;
};

// The inner image when it is compressed ("PFSC"): blocks of 64 KiB, each stored, deflated or all zeros, found through
// a table of offsets. One block and one page of the table are held, whatever the size of the game.
class Compressed {
public:
  explicit Compressed(Stream& file) : file_(file) {}
  bool open() {
    Bytes head(0x30);
    if (!file_.read(0, head.data(), head.size())) return false;
    block_ = le(head, 0x10, 8); table_ = le(head, 0x18, 8); size_ = le(head, 0x28, 8);
    return image_layout::detail::power(block_, 4096, 1 << 20) && le(head, 0xC, 4) == block_ && size_ && size_ / block_ < (1ULL << 32);
  }
  std::uint64_t inflated = 0;
  bool read(std::uint64_t offset, void* out, std::size_t size) {
    if (offset > size_ || size > size_ - offset) return false;
    auto* target = static_cast<unsigned char*>(out);
    while (size) {
      if (!load(offset / block_)) return false;
      const auto start = static_cast<std::size_t>(offset % block_), taken = std::min(size, static_cast<std::size_t>(block_) - start);
      std::memcpy(target, plain_.data() + start, taken);
      target += taken; offset += taken; size -= taken;
    }
    return true;
  }

private:
  static constexpr std::uint64_t page = 8192;
  bool place(std::uint64_t index, std::uint64_t& out) {
    if (page_.empty() || index / page != held_page_) {
      const auto last = size_ / block_ + (size_ % block_ != 0), first = index / page * page;
      if (index > last) return false;
      page_.resize(std::min(page, last + 1 - first) * 8);
      if (!file_.read(table_ + first * 8, page_.data(), page_.size())) { page_.clear(); return false; }
      held_page_ = index / page;
    }
    if (index % page * 8 >= page_.size()) return false;
    out = le(page_, index % page * 8, 8);
    return true;
  }
  bool load(std::uint64_t index) {
    if (!plain_.empty() && index == held_) return true;
    std::uint64_t start = 0, end = 0;
    if (!place(index, start) || !place(index + 1, end) || end <= start) return false;
    plain_.resize(block_);
    held_ = UINT64_MAX;
    const auto stored = end - start;
    if (stored == block_) { if (!file_.read(start, plain_.data(), block_)) return false; }
    else if (stored > block_) std::fill(plain_.begin(), plain_.end(), 0);
    else {
      packed_.resize(stored);
      uLongf length = static_cast<uLongf>(block_);
      if (!file_.read(start, packed_.data(), stored) || uncompress(plain_.data(), &length, packed_.data(), static_cast<uLong>(stored)) != Z_OK || length != block_) return false;
      ++inflated;
    }
    held_ = index;
    return true;
  }
  Stream& file_;
  std::uint64_t block_ = 0, table_ = 0, size_ = 0, held_ = UINT64_MAX, held_page_ = 0;
  Bytes plain_, packed_, page_;
};

bool safe_name(const std::string& name) {
  if (name.empty() || name.size() > 255 || name == "." || name == "..") return false;
  return std::none_of(name.begin(), name.end(), [](unsigned char c) { return c < 32 || c == 127 || c == '/' || c == '\\'; });
}
bool program(const std::string& name) {
  const auto text = image_layout::detail::lower(name);
  return text == "eboot.bin" || text.ends_with(".prx") || text.ends_with(".sprx") || text.ends_with(".elf") || text.ends_with(".self");
}

class Output {
public:
  Output(const Options& options, Result& result) : options_(options), result_(result) {}
  std::uint64_t total = 0;
  Failure folder(const std::string& path) {
    struct stat st;
    if (mkdir(path.c_str(), 0755) && (errno != EEXIST || lstat(path.c_str(), &st) || !S_ISDIR(st.st_mode))) return fail(path);
    return {};
  }
  template <class Source>
  Failure file(const std::string& path, std::uint64_t size, Source&& read) {
    const int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, program(path.substr(path.rfind('/') + 1)) ? 0755 : 0644);
    if (fd < 0) return fail(path);
    buffer_.resize(1024 * 1024);
    for (std::uint64_t done = 0; done < size;) {
      const auto count = static_cast<std::size_t>(std::min<std::uint64_t>(buffer_.size(), size - done));
      if (options_.cancelled && *options_.cancelled) { close(fd); return "Cancelled."; }
      if (!read(done, buffer_.data(), count)) { close(fd); return "Cannot read " + path.substr(path.rfind('/') + 1) + " from the package: it is damaged."; }
      for (std::size_t sent = 0; sent < count;) {
        const auto wrote = ::write(fd, buffer_.data() + sent, count - sent);
        if (wrote < 0 && errno == EINTR) continue;
        if (wrote <= 0) { const int code = errno; close(fd); errno = code; return fail(path); }
        sent += static_cast<std::size_t>(wrote);
      }
      done += count;
      result_.bytes += count;
      if (options_.progress) options_.progress(result_.bytes, total);
    }
    const bool synced = !fsync(fd);
    if (close(fd) || !synced) return fail(path);
    ++result_.files;
    return {};
  }

private:
  static Failure fail(const std::string& path) { return "Cannot write " + path + ": " + std::strerror(errno); }
  const Options& options_;
  Result& result_;
  Bytes buffer_;
};

struct Item { std::string path; std::uint64_t node = 0, size = 0; bool folder = false; };

// Every folder and file under `root`, folders before what they hold.
Failure walk(const Pfs& pfs, std::uint64_t root, std::vector<Item>& out) {
  struct Pending { std::string path; std::uint64_t node; std::size_t depth; };
  std::vector<Pending> pending{{"", root, 0}};
  while (!pending.empty()) {
    const auto folder = pending.back();
    pending.pop_back();
    Entries entries;
    if (folder.depth > max_depth || !pfs.list({"", folder.node}, entries)) return "Cannot read the package's folders.";
    for (const auto& entry : entries) {
      if (entry.name == "." || entry.name == "..") continue;
      Pfs::Node node;
      if (!safe_name(entry.name) || !pfs.node(entry.node, node) || node.folder != entry.folder) return "Cannot read the package's folders.";
      if (!node.folder && node.compressed) return "This package compresses files one by one, which is not supported.";
      const auto path = folder.path + "/" + entry.name;
      if (out.size() >= max_files) return "This package holds too many files.";
      out.push_back({path, entry.node, node.folder ? 0 : node.size, node.folder});
      if (node.folder) pending.push_back({path, entry.node, folder.depth + 1});
    }
  }
  return {};
}

void remove_tree(const std::vector<Item>& items, const std::string& root) {
  for (auto item = items.rbegin(); item != items.rend(); ++item) {
    const auto path = root + item->path;
    if (item->folder) rmdir(path.c_str()); else unlink(path.c_str());
  }
  rmdir(root.c_str());
}

Failure convert(const Options& options, Result& result) {
  struct File { int fd; ~File() { if (fd >= 0) close(fd); } } file{::open(options.package.c_str(), O_RDONLY | O_NOFOLLOW)};
  struct stat st;
  if (file.fd < 0 || fstat(file.fd, &st) || !S_ISREG(st.st_mode)) return std::string("Cannot open the package: ") + std::strerror(errno);
  const auto length = static_cast<std::uint64_t>(st.st_size);
  const Read raw = [&](std::uint64_t offset, void* out, std::size_t size) {
    if (offset > length || size > length - offset) return false;
    for (std::size_t done = 0; done < size;) {
      const auto count = pread(file.fd, static_cast<char*>(out) + done, size - done, static_cast<off_t>(offset + done));
      if (count < 0 && errno == EINTR) continue;
      if (count <= 0) return false;
      done += static_cast<std::size_t>(count);
    }
    return true;
  };
  Bytes head(0x480);
  if (!raw(0, head.data(), head.size()) || std::memcmp(head.data(), "\x7F" "CNT", 4)) return "Not a PS4 package.";
  const std::string content_id(reinterpret_cast<const char*>(head.data() + 0x40), 36);
  const auto plain = [](unsigned char c) { return (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'); };
  if (std::all_of(content_id.begin() + 7, content_id.begin() + 16, plain)) result.title = content_id.substr(7, 9);

  // What the console reads before mounting, its sce_sys files, is outside the image, each named in the package.
  struct Meta { std::string path; std::uint64_t offset, size; };
  std::vector<Meta> metas;
  const auto count = static_cast<std::uint32_t>(be(head, 0x10, 4));
  Bytes table(count <= max_entries ? count * 32 : 0), names;
  if (table.empty() || !raw(be(head, 0x18, 4), table.data(), table.size())) return "Cannot read the package's entries.";
  for (std::uint32_t i = 0; i < count; ++i) if (be(table, i * 32, 4) == 0x200) {
    names.resize(std::min<std::uint64_t>(be(table, i * 32 + 20, 4), 1024 * 1024));
    if (!raw(be(table, i * 32 + 16, 4), names.data(), names.size())) return "Cannot read the package's entries.";
  }
  for (std::uint32_t i = 0; i < count; ++i) {
    const auto at = i * 32;
    const auto id = be(table, at, 4), name_at = be(table, at + 4, 4), size = be(table, at + 20, 4);
    // Below are the package's own keys, digests and license.
    if (id < 0x400 || id == 0x400 || id == 0x401 || id == 0x409) continue;
    std::string name;
    for (auto p = name_at; name_at && p < names.size() && names[p]; ++p) name += static_cast<char>(names[p]);
    if (name.empty() && id == 0x1000) name = "param.sfo";
    if (name.empty()) continue;
    std::size_t start = 0;
    for (std::size_t end; start <= name.size(); start = end + 1) {
      end = std::min(name.find('/', start), name.size());
      if (!safe_name(name.substr(start, end - start))) return "This package names a file outside its folder.";
    }
    if (be(table, at + 8, 4) & 0x80000000) { result.skipped.push_back(name); continue; }
    if (size > max_entry_bytes) return "Cannot read the package's entries.";
    metas.push_back({"/sce_sys/" + name, be(table, at + 16, 4), size});
  }

  const auto image_at = be(head, 0x410, 8), image_size = be(head, 0x418, 8);
  if (!image_size || image_at > length || image_size > length - image_at) return "This package is cut short, or holds no game.";
  Decrypted outer_bytes(raw, image_at, image_size);
  const Read outer_read = [&](std::uint64_t offset, void* out, std::size_t size) { return outer_bytes.read(offset, out, size); };
  Bytes image(0x380);
  if (!outer_read(0, image.data(), image.size()) || le(image, 8, 8) != 20130315) return "Cannot read the package's image.";
  if (le(image, 0x1C, 2) & 4) {
    const Bytes seed(image.begin() + 0x370, image.begin() + 0x380);
    if (!outer_bytes.key(image_key(content_id), seed, be(head, 0x408, 8) >> 61 & 1, le(image, 0x20, 4))) return "Cannot decrypt the package's image.";
  }
  Pfs outer{outer_read, true};
  std::uint64_t root = 0;
  // A wrong key gives noise, which has no folders.
  if (!outer.open(root)) return "Not a fake package: its image does not open with a passcode of zeros.";
  Entries held;
  if (!outer.list({"", root}, held)) return "Cannot read the package's image.";
  Pfs::Node node;
  const auto inner_entry = std::find_if(held.begin(), held.end(), [](const Entry& entry) { return entry.name == "pfs_image.dat"; });
  if (inner_entry == held.end() || !outer.node(inner_entry->node, node)) return "This package holds no game image.";
  Stream inner_file(outer, node);
  std::array<char, 4> magic{};
  Compressed unpacked(inner_file);
  result.compressed = inner_file.read(0, magic.data(), 4) && !std::memcmp(magic.data(), "PFSC", 4);
  if (result.compressed && !unpacked.open()) return "Cannot read the package's compressed image.";
  const Read inner_read = [&](std::uint64_t offset, void* out, std::size_t size) {
    return result.compressed ? unpacked.read(offset, out, size) : inner_file.read(offset, out, size);
  };
  Pfs inner{inner_read};
  if (!inner.open(root)) return "Cannot read the game's image inside the package.";

  std::vector<Item> items;
  if (auto error = walk(inner, root, items); !error.empty()) return error;
  // The package's own sce_sys files join the image's.
  const auto known = [&](const std::string& path) { return std::any_of(items.begin(), items.end(), [&](const Item& item) { return item.path == path; }); };
  const auto from_image = items.size();
  std::vector<const Meta*> sources;
  for (const auto& meta : metas) {
    if (known(meta.path)) continue;
    for (auto slash = meta.path.find('/', 1); slash != std::string::npos; slash = meta.path.find('/', slash + 1))
      if (const auto parent = meta.path.substr(0, slash); !known(parent)) { items.push_back({parent, 0, 0, true}); sources.push_back(nullptr); }
    items.push_back({meta.path, 0, meta.size, false});
    sources.push_back(&meta);
  }
  Output output(options, result);
  for (const auto& item : items) output.total += item.size;
  if (!known("/eboot.bin") || !(known("/sce_sys/param.sfo"))) return "This package is not a game: it has no eboot.bin or param.sfo (an update or add-on).";
  if (output.total > options.max_bytes) return "Not enough space for the game's files.";
  if (options.list_only) {
    for (const auto& item : items) result.files += !item.folder;
    result.bytes = output.total;
    return {};
  }
  if (!lstat(options.folder.c_str(), &st)) return "The destination already exists.";
  const auto staging = options.folder + ".converting";
  if (mkdir(staging.c_str(), 0755)) return "Cannot create " + staging + ": " + std::strerror(errno);
  const auto write = [&](std::size_t i) -> Failure {
    const auto& item = items[i];
    const auto path = staging + item.path;
    if (item.folder) return output.folder(path);
    if (i >= from_image) {
      const auto& meta = *sources[i - from_image];
      return output.file(path, item.size, [&](std::uint64_t offset, void* out, std::size_t size) { return raw(meta.offset + offset, out, size); });
    }
    Pfs::Node found;
    if (!inner.node(item.node, found)) return "Cannot read the package's folders.";
    Stream source(inner, std::move(found));
    return output.file(path, item.size, [&](std::uint64_t offset, void* out, std::size_t size) { return source.read(offset, out, size); });
  };
  Failure error;
  for (std::size_t i = 0; i < items.size() && error.empty(); ++i) error = write(i);
  result.inflated = unpacked.inflated;
  if (error.empty() && rename(staging.c_str(), options.folder.c_str())) error = "Cannot name the finished folder: " + std::string(std::strerror(errno));
  if (!error.empty()) remove_tree(items, staging);
  return error;
}
}

Result to_folder(const Options& options) {
  Result result;
  result.error = convert(options, result);
  return result;
}
}
