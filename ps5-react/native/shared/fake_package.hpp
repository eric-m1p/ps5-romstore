// Copyright (C) 2026 half144 and PS5 React contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// Additional attribution term: see LICENSE-ATTRIBUTION.
#pragma once
#include <atomic>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

// PROTOTYPE, not used by the app: writes a PS4 fake package (.pkg, "\x7FCNT") out as a game folder, which
// ShadowMountPlus mounts without the package installer. A fake package is made without a secret: its keys come from
// its own content ID and a passcode of 32 zeros. Retail packages, and any with another passcode, are refused.
namespace fake_package {
struct Result {
  std::string error, title;       // `error` is empty on success.
  std::uint64_t files = 0, bytes = 0;
  std::vector<std::string> skipped;  // sce_sys files the package holds encrypted, which are not written.
  bool compressed = false;        // Whether the inner image was.
  std::uint64_t inflated = 0;     // Its 64 KiB blocks that needed inflating, of those read.
};
struct Options {
  std::string package, folder;    // `folder` must not exist; it appears whole, once every file is written.
  std::uint64_t max_bytes = UINT64_MAX;  // Refused before writing when the files take more.
  bool list_only = false;         // Reads every folder and writes nothing.
  std::atomic<bool>* cancelled = nullptr;
  std::function<void(std::uint64_t written, std::uint64_t total)> progress;
};
Result to_folder(const Options& options);
}
