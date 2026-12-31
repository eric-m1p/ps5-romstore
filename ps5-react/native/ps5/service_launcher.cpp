// Copyright (C) 2026 Overdrive contributors
// Copyright (C) 2026 half144 and PS5 React contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// Additional attribution term: see LICENSE-ATTRIBUTION.
// Packages.startService, adapted from Overdrive's service launcher. The service must outlive the app, so
// it goes to the payload loader like the package installer does. Only the ELF packaged with the app is
// ever sent: JavaScript passes no path and no arguments.
#include "packages.hpp"
#include "payload_loader.hpp"
#include "async_log.hpp"
#include "worker_thread.hpp"
#include <atomic>
#include <chrono>
#include <memory>
#include <mutex>
extern "C" int sceNetShutdown(int, int);

namespace companion {
#ifdef PS5_REACT_HEADLESS
std::uint32_t start(std::string& error) { error = "This is the companion service."; return 0; }
void cancel(std::uint32_t) {}
std::vector<Snapshot> poll() { return {}; }
void stop() {}
#else
namespace {
struct Launch {
  Snapshot snapshot;
  std::atomic<bool> cancelled{false}, done{false};
  std::mutex socket_mutex;
  int socket = -1;
  WorkerThread worker;
};
std::mutex guard;
std::shared_ptr<Launch> current;
std::uint32_t next_id = 1;
// The first start writes the service's certificates and evaluates its bundle.
constexpr auto kReadyTimeout = std::chrono::seconds(60);

// "log <text>" reports progress; "ready new", "ready existing" and "fail <reason>" end the start.
bool handle(Snapshot& snapshot, const std::string& line) {
  if (line == "ready new" || line == "ready existing") {
    snapshot.already_running = line == "ready existing";
    snapshot.state = "completed";
    return true;
  }
  if (line.starts_with("fail ")) { snapshot.error = line.substr(5); return true; }
  if (line.starts_with("log ")) async_log::write("[service] %s", line.c_str() + 4);
  return false;
}

void run(std::shared_ptr<Launch> launch) {
  Snapshot result = launch->snapshot;
  result.state = "failed";
  const int socket = payload_loader::send("pandora-service.elf", "PRS1\n", 1'000'000, "Packages.startService", result.error);
  if (socket >= 0) {
    { std::lock_guard lock(launch->socket_mutex); launch->socket = socket; }
    const auto deadline = std::chrono::steady_clock::now() + kReadyTimeout;
    std::string line;
    char buffer[512];
    bool ended = false, closed = false;
    // Receives give up every second, so the deadline and a cancel are seen.
    while (!ended && !closed && !launch->cancelled && std::chrono::steady_clock::now() < deadline) {
      const int count = payload_loader::receive(socket, buffer, sizeof buffer);
      closed = count == 0;
      for (int i = 0; i < count && !ended; ++i) {
        if (buffer[i] != '\n') { if (line.size() < 1024) line.push_back(buffer[i]); continue; }
        ended = handle(result, line);
        line.clear();
      }
    }
    if (!ended) result.error = closed ? "the service exited before it was ready; see service.log"
                                      : "the service was not ready within 60 s; see service.log";
    std::lock_guard lock(launch->socket_mutex);
    launch->socket = -1;
    payload_loader::close(socket);
  }
  if (launch->cancelled && result.state != "completed") { result.state = "cancelled"; result.error.clear(); }
  async_log::write("[service] start %s%s%s%s", result.state.c_str(), result.already_running ? " (already running)" : "",
                   result.error.empty() ? "" : ": ", result.error.c_str());
  std::lock_guard lock(guard);
  launch->snapshot = result;
  launch->done = true;
}

void interrupt(Launch& launch) {
  launch.cancelled = true;
  std::lock_guard lock(launch.socket_mutex);
  if (launch.socket >= 0) sceNetShutdown(launch.socket, 2);
}
}

std::uint32_t start(std::string& error) {
  std::lock_guard lock(guard);
  if (current) { error = "The service is already starting; poll its completion first."; return 0; }
  auto launch = std::make_shared<Launch>();
  launch->snapshot.id = next_id++;
  launch->snapshot.state = "starting";
  current = launch;
  if (!launch->worker.start([launch] { run(launch); }, 512 * 1024)) {
    current.reset();
    error = "Cannot start the service launcher thread.";
    return 0;
  }
  return launch->snapshot.id;
}

void cancel(std::uint32_t id) {
  std::lock_guard lock(guard);
  if (current && current->snapshot.id == id) interrupt(*current);
}

std::vector<Snapshot> poll() {
  std::shared_ptr<Launch> launch;
  Snapshot snapshot;
  {
    std::lock_guard lock(guard);
    if (!current) return {};
    launch = current;
    snapshot = launch->snapshot;
    if (launch->done) current.reset();
    else launch.reset();
  }
  // Outside the lock: the thread takes it last, to publish its result.
  if (launch) launch->worker.join();
  return {snapshot};
}

void stop() {
  std::shared_ptr<Launch> launch;
  { std::lock_guard lock(guard); launch = std::move(current); }
  if (!launch) return;
  interrupt(*launch);
  launch->worker.join();
}
#endif
}
