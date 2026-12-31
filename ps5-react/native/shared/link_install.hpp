// Copyright (C) 2026 half144 and PS5 React contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// Additional attribution term: see LICENSE-ATTRIBUTION.
#pragma once
#include "range_relay.hpp"
#include <cstdint>
#include <string>
#include <vector>

// Installs a package from its link while it downloads: range_relay serves it on 127.0.0.1 and
// pkg-installer.elf hands that address to the console's install service. Companion service only.
namespace link_install {
struct Request {
  range_relay::Options source;
  std::string content_id, name;
  bool update = false;
  // The console already has this install: serve and watch, never submit.
  bool resume = false;
};
struct Snapshot {
  std::uint32_t id = 0;
  // queued, probing, submitting, installing; then completed, failed or cancelled.
  std::string state = "queued", error;
  // Why it failed: "memory", "port", "loader", "refused" (the console said no; `result` is its code), "install"
  // (it failed later; same), "gone" (the console no longer knows it), "changed", "unknown" (nobody can tell
  // whether it finished), or a probe's own (range_relay.hpp).
  std::string code;
  std::uint32_t result = 0;
  // The two status words that may hold an error, as last read.
  std::uint32_t words[2] = {0, 0};
  std::string status;  // The console's stage: transferring, paused, promoting, playable...
  std::uint64_t written = 0, total = 0;
  bool submitted = false;  // The console has it: it must not be handed over again.
  bool handed = false;     // It was given the address, and may have it even if it never said so.
  bool console_cancelled = false;
  range_relay::Snapshot relay;
  range_relay::Probe probe;
  bool probed = false;
  long http_status = 0;
};
std::uint32_t probe(std::string url, std::vector<std::string> headers, std::string& error);
std::uint32_t install(Request request, std::string& error);
void set_source(std::uint32_t id, const std::string& url, const std::vector<std::string>& headers);
// A probe just stops. An install is cancelled on the console too; `console_cancelled` says whether it agreed.
void cancel(std::uint32_t id);
std::vector<Snapshot> poll();
// For the service's end: the console keeps its install, and a later `resume` serves it again.
void stop();
// 128 random bits in hexadecimal, the unguessable part of the address. Empty without randomness.
std::string token();
}
