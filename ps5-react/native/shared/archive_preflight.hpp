// Copyright (C) 2026 half144 and PS5 React contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// Additional attribution term: see LICENSE-ATTRIBUTION.
#pragma once
#include <chrono>
#include <cstdint>
#include <string>
#include <vector>
namespace archives {
// Reads the archive headers before libarchive does and returns why the archive must be refused, or an
// empty string when its declared decoder windows fit the console's memory budget.
std::string preflight(const std::vector<std::string>& sources);
// What the headers say about who can extract the archive.
struct Declared {
  // The decoder memory a 7z's folders declare (the largest, as they decode one at a time), 0 when its headers
  // could not be read: a 7z refused for memory alone can go to rar-extract, which has the console's memory
  // rather than the app's heap.
  std::uint64_t seven_zip_memory = 0;
  // A RAR5 libarchive may try in the app before rar-extract: one whole volume read to its end block, not
  // solid, nothing encrypted, every size and CRC32 known and the original RAR5 compression. `rar_total` is
  // what its files unpack to, `rar_checksums` each file's CRC32 in order, folders left out: libarchive never
  // checks a stored file's.
  bool rar_in_app = false;
  std::uint64_t rar_total = 0;
  std::vector<std::uint32_t> rar_checksums;
  // The largest dictionary of a RAR5 refused for the app heap's memory alone, 0 otherwise: rar-extract, which
  // holds it once where libarchive holds it twice, can take it.
  std::uint64_t rar_window = 0;
};
std::string preflight(const std::vector<std::string>& sources, Declared& declared);
struct Inspection { std::string kind, refusal, game = {}; std::uint32_t unit = 0; std::string title = {}; bool unknown = false; };
// What the leading bytes of the ordered volumes are ("rar", "7z", "zip", "tar", "tar.gz", "tar.bz2",
// "tar.xz", "tar.zst", "pkg", "exfat", "ffpkg", "ffpfs", "ffpfsc" or empty), and for an archive, a
// refusal its headers read so far already justify. Works on a partial download, holes included.
// `title` is a package's own title ID. `unknown`: the file was read and nothing names it, unlike an empty
// kind alone, which a read that failed or a download's hole gives too.
// For an image, `game` says whether a game is at its root and `unit` is its allocation unit (image_layout.hpp).
// For a RAR, the walk reads at least the first file header, then stops once a header starts past
// `inspect_budget` (100 ms; tests change it).
Inspection inspect(const std::vector<std::string>& sources);
extern std::chrono::milliseconds inspect_budget;

// inspect() on a worker thread, for the render thread: its reads wait on a drive a download keeps
// busy, which held a tester's screen for 12 s. Waits at most `wait` for the answer. When the headers
// are still being read, `pending` is set and the result is the previous answer for the same sources
// (empty when none); the read finishes in the background and the next call for them returns it.
struct PendingInspection { Inspection inspection; bool pending = false; };
PendingInspection inspect_soon(const std::vector<std::string>& sources, std::chrono::milliseconds wait);
// Joins the worker, after any read in progress; inspect_soon() starts it again.
void stop_inspections();
// Tests only: a pause before each worker read, to stand in for a slow drive.
extern std::chrono::milliseconds inspect_delay;
}
