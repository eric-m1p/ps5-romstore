// Copyright (C) 2026 half144 and PS5 React contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// Additional attribution term: see LICENSE-ATTRIBUTION.
#include "link_install.hpp"
#include "network.hpp"
#include "payload_loader.hpp"
#include "thread_name.hpp"
#include "worker_thread.hpp"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <mutex>
#include <openssl/rand.h>
#include <unistd.h>

namespace link_install {
namespace {
using Clock = std::chrono::steady_clock;
constexpr int send_timeout_us = 30'000'000, receive_timeout_us = 1'000'000;
// The helper speaks every second, or every five while the console prepares a package.
constexpr auto helper_silence = std::chrono::seconds(45);
// Helpers sent again in a row after one is lost: rest mode, or a loader that was restarted. Not counted while the
// console still takes the package: giving up closes the address it reads from.
constexpr unsigned max_watches = 60;

struct Task {
  Request request;
  Snapshot snapshot;
  std::atomic<bool> cancelled{false}, stopping{false};
  std::mutex mutex;
  WorkerThread worker;
};
std::mutex guard;
std::vector<std::shared_ptr<Task>> tasks;
std::uint32_t next_id = 1;

bool terminal(const std::string& state) { return state == "completed" || state == "failed" || state == "cancelled"; }

void finish(Task& task, const char* state, const std::string& code = {}, const std::string& error = {}) {
  std::lock_guard lock(task.mutex);
  task.snapshot.state = state;
  task.snapshot.code = code;
  task.snapshot.error = error;
}

void set_state(Task& task, const char* state) {
  std::lock_guard lock(task.mutex);
  task.snapshot.state = state;
}

// ---- One conversation with pkg-installer.elf ----

enum class Heard { Line, Quiet, Closed };
class Helper {
public:
  ~Helper() { close(); }
  bool open(const std::string& command, const std::string& target, const std::string& name, std::string& error) {
    socket_ = payload_loader::send("pkg-installer.elf", "PKI3\n" + command + "\n" + target + "\n" + name + "\n", send_timeout_us,
                                   "Packages.installLink", error);
    if (socket_ < 0) return false;
    payload_loader::receive_timeout(socket_, receive_timeout_us);
    heard_ = Clock::now();
    return true;
  }
  // Waits about a second for the next line.
  Heard line(std::string& out) {
    for (;;) {
      if (const auto end = pending_.find('\n'); end != std::string::npos) {
        out = pending_.substr(0, end);
        pending_.erase(0, end + 1);
        return Heard::Line;
      }
      char buffer[1024];
      const auto asked = Clock::now();
      const int count = payload_loader::receive(socket_, buffer, sizeof buffer);
      if (count == 0 || pending_.size() > 65536) return Heard::Closed;
      if (count < 0) {
        if (Clock::now() - heard_ > helper_silence) return Heard::Closed;
        // An error that is no timeout comes back at once.
        if (Clock::now() - asked < std::chrono::milliseconds(100)) usleep(200'000);
        return Heard::Quiet;
      }
      heard_ = Clock::now();
      pending_.append(buffer, static_cast<std::size_t>(count));
    }
  }
  void close() { if (socket_ >= 0) payload_loader::close(socket_); socket_ = -1; }
private:
  int socket_ = -1;
  std::string pending_;
  Clock::time_point heard_{};
};

struct Fault { std::uint32_t code = 0; std::string reason; };
Fault read_fault(const std::string& line) {
  return {static_cast<std::uint32_t>(std::strtoul(line.c_str() + 5, nullptr, 16)), line.size() > 14 ? line.substr(14) : std::string("refused")};
}
std::string say_fault(const Fault& fault) {
  char code[16];
  std::snprintf(code, sizeof code, " (0x%08X)", fault.code);
  return fault.reason + code;
}

void sleep_unless(const Task& task, unsigned ms) {
  for (unsigned at = 0; at < ms && !task.cancelled && !task.stopping; at += 100) usleep(100'000);
}

bool cancel_on_console(const std::string& content_id) {
  Helper helper;
  std::string error, line;
  if (!helper.open("cancel", content_id, "", error)) { network::platform_log(("install: not cancelled on the console: " + error).c_str()); return false; }
  for (unsigned quiet = 0; quiet < 20;) {
    const Heard heard = helper.line(line);
    if (heard == Heard::Closed) break;
    if (heard == Heard::Quiet) { ++quiet; continue; }
    if (line == "ok") return true;
    if (line.starts_with("fail ")) { network::platform_log(("install: the console did not cancel: " + say_fault(read_fault(line))).c_str()); return false; }
  }
  return false;
}

// Follows one install to its end. The relay is up.
class Follower {
public:
  explicit Follower(Task& task) : task_(task), resume_(task.request.resume), submitted_(resume_) {}

  // The final state is set, or the task was cancelled or stopped.
  void run() {
    const Request& request = task_.request;
    unsigned watches = 0;
    bool asked = false;
    std::uint64_t taken = 0;
    { std::lock_guard lock(task_.mutex); task_.snapshot.submitted = task_.snapshot.handed = submitted_; }
    while (!done_ && !task_.cancelled && !task_.stopping) {
      if (const auto relay = range_relay::snapshot(); !relay.fatal.empty()) return end("failed", "changed", relay.fatal);
      else if (relay.delivered > taken) { taken = relay.delivered; watches = 0; }
      Helper helper;
      std::string error;
      const bool submit = !resume_ && !asked;
      if (submit) set_state(task_, "submitting");
      if (!helper.open(submit ? "install" : "watch", submit ? range_relay::url() + " " + request.content_id : request.content_id,
                       submit ? request.name : "", error)) {
        // Before the first request nothing has happened: the package can be saved instead.
        if (submit) return end("failed", "loader", error);
        if (++watches > max_watches) return end("failed", "unknown", error);
        sleep_unless(task_, 5000);
        continue;
      }
      asked = true;
      { std::lock_guard lock(task_.mutex); task_.snapshot.handed = true; }
      heard_ = false;
      listen(helper);
      if (done_ || task_.cancelled || task_.stopping) return;
      if (heard_) watches = 0;
      network::platform_log("install: the helper stopped answering; watching again");
      if (++watches > max_watches) return end("failed", "unknown", "the installer helper keeps stopping");
      sleep_unless(task_, 2000);
    }
  }

private:
  void end(const char* state, const std::string& code = {}, const std::string& error = {}) {
    done_ = true;
    finish(task_, state, code, error);
  }

  bool all_taken() const {
    const auto relay = range_relay::snapshot();
    return relay.delivered >= task_.request.source.total - task_.request.source.total / 100;
  }

  void listen(Helper& helper) {
    std::string line;
    while (!done_ && !task_.cancelled && !task_.stopping) {
      const Heard heard = helper.line(line);
      if (heard == Heard::Closed) return;
      if (const auto relay = range_relay::snapshot(); !relay.fatal.empty()) return end("failed", "changed", relay.fatal);
      if (heard == Heard::Line) take(line);
    }
  }

  void take(const std::string& line) {
    if (line.starts_with("started ")) {
      submitted_ = true;
      std::lock_guard lock(task_.mutex);
      task_.snapshot.submitted = true;
      task_.snapshot.state = "installing";
      return;
    }
    if (line.starts_with("e ")) {
      unsigned first = 0, second = 0;
      if (std::sscanf(line.c_str() + 2, "%x %x", &first, &second) != 2) return;
      network::platform_log(("install: status words 0x3C=" + line.substr(2, 8) + " 0xA0=" + line.substr(11)).c_str());
      std::lock_guard lock(task_.mutex);
      task_.snapshot.words[0] = first; task_.snapshot.words[1] = second;
      return;
    }
    if (line == "gone") return gone();
    if (line.starts_with("fail ")) {
      const Fault fault = read_fault(line);
      { std::lock_guard lock(task_.mutex); task_.snapshot.result = fault.code; }
      return end("failed", submitted_ ? "install" : "refused", say_fault(fault));
    }
    if (line.starts_with("p ")) progress(line);
  }

  void progress(const std::string& line) {
    heard_ = true;
    unsigned long long done = 0, total = 0;
    char stage[32] = {};
    int seen = 0;
    if (std::sscanf(line.c_str() + 2, "%llu %llu %31s %d", &done, &total, stage, &seen) < 3) return;
    seen_ |= seen != 0;
    submitted_ = true;
    {
      std::lock_guard lock(task_.mutex);
      Snapshot& snapshot = task_.snapshot;
      if (stage != snapshot.status) network::platform_log(("install: the console says " + std::string(stage)).c_str());
      snapshot.written = done; snapshot.total = total; snapshot.status = stage;
      snapshot.submitted = true;
      snapshot.state = "installing";
    }
    if (std::string_view(stage) != "playable") { playable_ = 0; return; }
    ++playable_;
    // An update has its game's content ID, and the game is playable all along: the word alone proves nothing
    // until this install was seen at work, or the console took the whole package.
    if (seen_ || all_taken()) return complete();
    if (playable_ < 10) return;
    if (resume_ && !task_.request.update) return complete();
    if (range_relay::snapshot().idle_ms > 60'000) end("failed", "unknown", "the console says the game is playable, but took only part of the package");
  }

  void gone() {
    // An install that ended is forgotten after a while; so is one the person cancelled there.
    if (submitted_ && all_taken()) return complete();
    if (!submitted_ && ++unanswered_ < 5) return;  // It may not list what it was just handed yet; watched again.
    end("failed", submitted_ ? "gone" : "loader", submitted_ ? "the console no longer has this install" : "the installer helper stopped before it answered");
  }

  void complete() {
    // The last ranges may still be on their way.
    for (unsigned waited = 0; waited < 300 && range_relay::snapshot().idle_ms < 3000 && !task_.stopping; ++waited) usleep(100'000);
    end("completed");
  }

  Task& task_;
  bool resume_, submitted_, seen_ = false, done_ = false, heard_ = false;
  unsigned playable_ = 0, unanswered_ = 0;
};

void run_install(const std::shared_ptr<Task>& task) {
  name_thread("link-install");
  std::string error;
  if (!range_relay::start(task->request.source, error)) {
    finish(*task, "failed", error.find("memory") != std::string::npos ? "memory" : "port", error);
    return;
  }
  Follower(*task).run();
  if (task->cancelled && !task->stopping) {
    // Stopped first, so a console still preparing the package lets go of it.
    range_relay::stop();
    const bool agreed = cancel_on_console(task->request.content_id);
    std::lock_guard lock(task->mutex);
    task->snapshot.console_cancelled = agreed;
    task->snapshot.state = "cancelled";
    return;
  }
  { const auto last = range_relay::snapshot(); std::lock_guard lock(task->mutex); task->snapshot.relay = last; }
  range_relay::stop();
  std::lock_guard lock(task->mutex);
  if (!terminal(task->snapshot.state)) task->snapshot.state = "cancelled";
}

void run_probe(const std::shared_ptr<Task>& task) {
  name_thread("link-probe");
  set_state(*task, "probing");
  range_relay::Probe result;
  std::string code, error;
  long status = 0;
  const bool ok = range_relay::probe(task->request.source.url, task->request.source.headers, task->cancelled, result, code, error, status);
  std::lock_guard lock(task->mutex);
  task->snapshot.probe = result;
  task->snapshot.probed = ok;
  task->snapshot.http_status = status;
  task->snapshot.code = code; task->snapshot.error = error;
  task->snapshot.state = task->cancelled ? "cancelled" : ok ? "completed" : "failed";
}

std::uint32_t add(std::shared_ptr<Task> task, void (*run)(const std::shared_ptr<Task>&), std::string& error) {
  std::lock_guard lock(guard);
  task->snapshot.id = next_id++;
  if (!task->worker.start([task, run] { run(task); }, 1024 * 1024)) { error = "cannot start a thread"; return 0; }
  tasks.push_back(task);
  return task->snapshot.id;
}
bool installs(const Task& task) { return !task.request.content_id.empty(); }
}

std::uint32_t probe(std::string url, std::vector<std::string> headers, std::string& error) {
  auto task = std::make_shared<Task>();
  task->request.source.url = std::move(url);
  task->request.source.headers = std::move(headers);
  return add(std::move(task), run_probe, error);
}

std::uint32_t install(Request request, std::string& error) {
  {
    std::lock_guard lock(guard);
    for (const auto& task : tasks) if (installs(*task)) { error = "a package is already installing; poll its completion first"; return 0; }
  }
  auto task = std::make_shared<Task>();
  task->request = std::move(request);
  return add(std::move(task), run_install, error);
}

void set_source(std::uint32_t id, const std::string& url, const std::vector<std::string>& headers) {
  std::lock_guard lock(guard);
  for (const auto& task : tasks) if (task->snapshot.id == id && installs(*task)) range_relay::set_source(url, headers);
}

void cancel(std::uint32_t id) {
  std::lock_guard lock(guard);
  for (const auto& task : tasks) if (task->snapshot.id == id) task->cancelled = true;
}

std::vector<Snapshot> poll() {
  std::vector<Snapshot> out;
  std::lock_guard lock(guard);
  for (auto at = tasks.begin(); at != tasks.end();) {
    Task& task = **at;
    Snapshot snapshot;
    { std::lock_guard task_lock(task.mutex); snapshot = task.snapshot; }
    const bool ended = terminal(snapshot.state);
    if (installs(task) && !ended) snapshot.relay = range_relay::snapshot();
    out.push_back(std::move(snapshot));
    if (ended) { task.worker.join(); at = tasks.erase(at); } else ++at;
  }
  return out;
}

void stop() {
  std::vector<std::shared_ptr<Task>> ending;
  { std::lock_guard lock(guard); ending.swap(tasks); }
  for (const auto& task : ending) {
    task->stopping = true;
    if (!installs(*task)) task->cancelled = true;
  }
  for (const auto& task : ending) task->worker.join();
}

std::string token() {
  unsigned char bytes[16];
  if (RAND_bytes(bytes, sizeof bytes) != 1) return {};
  std::string out;
  for (const unsigned char byte : bytes) { out += "0123456789abcdef"[byte >> 4]; out += "0123456789abcdef"[byte & 15]; }
  return out;
}
}
