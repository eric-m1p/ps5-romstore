// Copyright (C) 2026 half144 and PS5 React contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// Additional attribution term: see LICENSE-ATTRIBUTION.
#include "packages.hpp"
#include <cstdlib>
#include <cstring>
#include <mutex>

// The preview has no console to install into: each request fails on its first poll, as a refused one would.
namespace packages {
namespace {
std::mutex guard;
std::vector<Snapshot> pending;
std::uint32_t next_id = 1;
}
std::uint32_t install(std::string, std::string, std::string&) {
  std::lock_guard lock(guard);
  Snapshot snapshot;
  snapshot.id = next_id++;
  snapshot.state = "failed";
  snapshot.error = "Installing a PKG requires a PS5.";
  pending.push_back(snapshot);
  return snapshot.id;
}
void cancel(std::uint32_t) {}
std::vector<Snapshot> poll() {
  std::lock_guard lock(guard);
  std::vector<Snapshot> out;
  out.swap(pending);
  return out;
}
void stop() {}
// No loader, unless PS5_REACT_LOADER=1 says there is one: nothing on this computer's port is asked.
bool loader_available() {
  const char* value = std::getenv("PS5_REACT_LOADER");
  return value && !std::strcmp(value, "1");
}
}

// The preview keeps the app's own queue: there is no payload loader to run the service.
namespace companion {
std::uint32_t start(std::string& error) { error = "The companion service requires a PS5."; return 0; }
void cancel(std::uint32_t) {}
std::vector<Snapshot> poll() { return {}; }
void stop() {}
}
