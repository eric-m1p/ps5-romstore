// Copyright (C) 2026 half144 and PS5 React contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// Additional attribution term: see LICENSE-ATTRIBUTION.
#pragma once
#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

// A remote file on 127.0.0.1, for the console's package installer to read while it installs. Nothing is
// written to disk: the ranges it asks for come out of a window of memory that is filled ahead of it over
// several connections. One file at a time; the companion service owns it.
namespace range_relay {
constexpr std::uint16_t default_port = 9061;

struct Options {
  std::string url, token;
  std::vector<std::string> headers;
  // What the probe read; a later answer that disagrees is another file.
  std::uint64_t total = 0;
  std::string etag, last_modified, head_digest;
  // The most memory the window takes. A console that refuses it gets half, then a quarter.
  std::uint64_t window_bytes = 96ull << 20;
  std::uint64_t block_bytes = 4ull << 20;
  unsigned connections = 12;
  // How long a request waits for bytes the source has not given yet, before its connection is closed. Never
  // answered with an error: the installer is reported to give up at once on a 503.
  unsigned hold_ms = 300'000;
  std::uint16_t port = default_port;
};

struct Snapshot {
  bool running = false;
  std::uint16_t port = 0;
  std::uint64_t delivered = 0;   // Distinct bytes the installer took.
  std::uint64_t buffered = 0;    // In memory, not yet taken.
  std::uint64_t window = 0;      // Memory held.
  std::uint64_t fetched = 0;     // Bytes that came from the source, repeats included.
  unsigned connections = 0, requests = 0;
  std::uint64_t waiting_ms = 0;  // How long the longest-waiting request has had no byte.
  std::uint64_t idle_ms = 0;     // Since the installer last asked or took anything.
  std::string source_error;      // The source stopped giving the file; `source_gone` when its link is no good.
  bool source_gone = false;
  std::string fatal;             // The file changed: nothing more is served.
};

// Takes the memory and opens the port; false with `error` when either is refused.
bool start(const Options& options, std::string& error);
// A new link for the same file: its answers must still match.
void set_source(const std::string& url, const std::vector<std::string>& headers);
Snapshot snapshot();
// Gives the memory back.
void stop();
// The address handed to the installer.
std::string url();

struct Probe {
  std::uint64_t total = 0;
  std::string etag, last_modified, content_id, head_digest;
  bool ps5 = false, update = false;
};
// Reads a package's start and end from its link, in two or three ranged requests. False with `error` when it
// cannot be installed from there; `code` says why: "range", "package", "http", "network" or "cancelled".
bool probe(const std::string& url, const std::vector<std::string>& headers, const std::atomic<bool>& cancelled,
           Probe& out, std::string& code, std::string& error, long& status);
}
