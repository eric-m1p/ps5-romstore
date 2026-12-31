// Copyright (C) 2026 Overdrive contributors
// Copyright (C) 2026 half144 and PS5 React contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// Additional attribution term: see LICENSE-ATTRIBUTION.
// Adapted from the Overdrive independent service (native/service).
//
// pandora-service.elf: the app's service.js in QuickJS with the engine's native I/O and no renderer, sound
// or input. The payload loader runs it, so it outlives the app. It opens no port: the app and the service
// talk through files under /data, and its only start-up input is the launcher's one-line request.
#include "platform.hpp"
#include "resource_io.hpp"
#include "app_config.hpp"
#include "archives.hpp"
#include "browser_capture.hpp"
#include "host_api.hpp"
#include "link_install.hpp"
#include "network.hpp"
#include "packages.hpp"
#include "removals.hpp"
#include "service.generated.hpp"
#include "thread_name.hpp"
#include "worker_thread.hpp"
#include <algorithm>
#include <cerrno>
#include <chrono>
#include <climits>
#include <cmath>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <map>
#include <mutex>
#include <poll.h>
#include <string_view>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#include <utility>
#include <vector>

namespace service {
bool prepare_resource(const std::string& name, bool list_directory) {
  static std::mutex guard;
  std::lock_guard lock(guard);
  for (const auto& asset : kServiceAssets) {
    const std::string_view key = asset.name;
    const bool inside = name.empty() || key.starts_with(name + "/");
    if (inside && !list_directory) return resource_directory(name.empty() ? resources : resources + "/" + name);
    if ((inside || key == name) &&
        !materialize_resource(resources, asset.name, kServiceData + asset.offset, asset.size)) return false;
  }
  return true;
}
}

namespace {
constexpr std::size_t kHeapBytes = 96 * 1024 * 1024, kStackBytes = 8 * 1024 * 1024;
constexpr std::size_t kMaxTimers = 1024;
constexpr const char* kResourcePrefix = "runtime-";

volatile std::sig_atomic_t stopping = 0;
std::int64_t started = 0;
int exit_code = 0;
bool launcher_waits = true;

struct Timer { JSValue callback; std::vector<JSValue> args; std::int64_t due, interval; };
std::map<std::int32_t, Timer> timers;
std::int32_t next_timer = 1;
// Rejections without a handler, kept until the job queue empties: a later await may still adopt one.
std::vector<std::pair<JSValue, JSValue>> rejections;

std::int64_t clock_ms() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

// To the app's launcher (native/ps5/service_launcher.cpp), until the start is decided.
void tell_launcher(const std::string& line) {
  if (launcher_waits) (void)!write(STDOUT_FILENO, (line + "\n").c_str(), line.size() + 1);
}

// The last answer. The connection is then dropped: it belongs to an app that may close at any time.
void answer_launcher(const std::string& line) {
  tell_launcher(line);
  launcher_waits = false;
  const int null = open("/dev/null", O_RDWR);
  for (const int fd : {STDIN_FILENO, STDOUT_FILENO, STDERR_FILENO}) {
    if (null >= 0) dup2(null, fd);
    else close(fd);
  }
  if (null > STDERR_FILENO) close(null);
}

void stage(const std::string& name) {
  const std::string line = name + " at " + std::to_string(clock_ms() - started) + " ms";
  service::log(line.c_str());
  tell_launcher("log " + line);
}

int fail(const std::string& reason) {
  service::log(("start failed: " + reason).c_str());
  answer_launcher("fail " + reason);
  return 1;
}

std::string describe(JSContext* ctx, JSValueConst error) {
  std::string text;
  if (const char* message = JS_ToCString(ctx, error)) { text = message; JS_FreeCString(ctx, message); }
  else JS_FreeValue(ctx, JS_GetException(ctx));
  JSValue stack = JS_IsObject(error) ? JS_GetPropertyStr(ctx, error, "stack") : JS_UNDEFINED;
  if (JS_IsString(stack))
    if (const char* trace = JS_ToCString(ctx, stack)) { text += '\n'; text += trace; JS_FreeCString(ctx, trace); }
  JS_FreeValue(ctx, stack);
  return text;
}

std::string take_exception(JSContext* ctx) {
  JSValue error = JS_GetException(ctx);
  const std::string text = describe(ctx, error);
  JS_FreeValue(ctx, error);
  return text;
}

void rejection(JSContext* ctx, JSValueConst promise, JSValueConst reason, bool handled, void*) {
  if (!handled) { rejections.emplace_back(JS_DupValue(ctx, promise), JS_DupValue(ctx, reason)); return; }
  for (auto item = rejections.begin(); item != rejections.end(); ++item)
    if (JS_VALUE_GET_PTR(item->first) == JS_VALUE_GET_PTR(promise)) {
      JS_FreeValue(ctx, item->first);
      JS_FreeValue(ctx, item->second);
      rejections.erase(item);
      return;
    }
}

void report_rejections(JSContext* ctx, bool print) {
  for (auto& [promise, reason] : std::exchange(rejections, {})) {
    if (print) service::log(("unhandled rejection: " + describe(ctx, reason)).c_str());
    JS_FreeValue(ctx, promise);
    JS_FreeValue(ctx, reason);
  }
}

void free_timer(JSContext* ctx, Timer& timer) {
  JS_FreeValue(ctx, timer.callback);
  for (JSValue arg : timer.args) JS_FreeValue(ctx, arg);
}

JSValue set_timer(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv, int repeats) {
  if (argc < 1 || !JS_IsFunction(ctx, argv[0])) return JS_ThrowTypeError(ctx, "Timers take a function.");
  if (timers.size() >= kMaxTimers) return JS_ThrowRangeError(ctx, "Too many timers.");
  double delay = 0;
  if (argc > 1 && JS_ToFloat64(ctx, &delay, argv[1])) return JS_EXCEPTION;
  const auto wait = static_cast<std::int64_t>(std::isfinite(delay) ? std::clamp(delay, 1.0, 2147483647.0) : 1.0);
  Timer timer{JS_DupValue(ctx, argv[0]), {}, clock_ms() + wait, repeats ? wait : 0};
  for (int i = 2; i < argc; ++i) timer.args.push_back(JS_DupValue(ctx, argv[i]));
  while (next_timer <= 0 || timers.count(next_timer)) next_timer = next_timer <= 0 || next_timer == INT_MAX ? 1 : next_timer + 1;
  const std::int32_t id = next_timer;
  next_timer = id == INT_MAX ? 1 : id + 1;
  timers.emplace(id, std::move(timer));
  return JS_NewInt32(ctx, id);
}

JSValue clear_timer(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
  std::int32_t id = 0;
  if (argc < 1 || !JS_IsNumber(argv[0])) return JS_UNDEFINED;
  if (JS_ToInt32(ctx, &id, argv[0])) return JS_EXCEPTION;
  if (auto found = timers.find(id); found != timers.end()) {
    free_timer(ctx, found->second);
    timers.erase(found);
  }
  return JS_UNDEFINED;
}

JSValue print(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv) {
  std::string line;
  for (int i = 0; i < argc; ++i) {
    const char* text = JS_ToCString(ctx, argv[i]);
    if (!text) return JS_EXCEPTION;
    if (i) line += ' ';
    line += text;
    JS_FreeCString(ctx, text);
  }
  service::log(line.c_str());
  return JS_UNDEFINED;
}

void install_globals(JSContext* ctx) {
  JSValue global = JS_GetGlobalObject(ctx), console = JS_NewObject(ctx);
  for (const char* name : {"log", "info", "debug", "warn", "error"})
    JS_SetPropertyStr(ctx, console, name, JS_NewCFunction(ctx, print, name, 1));
  JS_SetPropertyStr(ctx, global, "console", console);
  JS_SetPropertyStr(ctx, global, "setTimeout", JS_NewCFunctionMagic(ctx, set_timer, "setTimeout", 2, JS_CFUNC_generic_magic, 0));
  JS_SetPropertyStr(ctx, global, "setInterval", JS_NewCFunctionMagic(ctx, set_timer, "setInterval", 2, JS_CFUNC_generic_magic, 1));
  for (const char* name : {"clearTimeout", "clearInterval"})
    JS_SetPropertyStr(ctx, global, name, JS_NewCFunction(ctx, clear_timer, name, 1));
  // Changes with the script or any packaged file, so the app can tell an older service from its own.
  JS_SetPropertyStr(ctx, global, "__ps5ReactServiceIdentity", JS_NewString(ctx, kServiceIdentity));
  JS_FreeValue(ctx, global);
}

// A callback that throws is logged and the service goes on: its other downloads are still good.
void run_timers(JSContext* ctx) {
  const std::int64_t now = clock_ms();
  std::vector<std::int32_t> due;
  for (const auto& [id, timer] : timers) if (timer.due <= now) due.push_back(id);
  std::sort(due.begin(), due.end(), [](std::int32_t a, std::int32_t b) {
    const std::int64_t left = timers.at(a).due, right = timers.at(b).due;
    return left != right ? left < right : a < b;
  });
  for (const std::int32_t id : due) {
    const auto found = timers.find(id);
    if (found == timers.end()) continue;
    // Held apart from the map: the callback may clear itself or add timers.
    Timer call{JS_DupValue(ctx, found->second.callback), {}, 0, 0};
    for (JSValue arg : found->second.args) call.args.push_back(JS_DupValue(ctx, arg));
    if (found->second.interval) found->second.due = now + found->second.interval;
    else { free_timer(ctx, found->second); timers.erase(found); }
    JSValue result = JS_Call(ctx, call.callback, JS_UNDEFINED, static_cast<int>(call.args.size()), call.args.data());
    if (JS_IsException(result)) service::log(("uncaught in a timer: " + take_exception(ctx)).c_str());
    JS_FreeValue(ctx, result);
    free_timer(ctx, call);
  }
}

void run_jobs(JSRuntime* runtime, JSContext* ctx) {
  JSContext* job = nullptr;
  for (int i = 0; i < 10000 && JS_IsJobPending(runtime); ++i)
    if (JS_ExecutePendingJob(runtime, &job) < 0) service::log(("uncaught in a promise job: " + take_exception(ctx)).c_str());
  if (!JS_IsJobPending(runtime)) report_rejections(ctx, true);
}

void run_script() {
  name_thread("service");
  JSRuntime* runtime = JS_NewRuntime();
  JSContext* ctx = nullptr;
  if (runtime) {
    JS_SetMemoryLimit(runtime, kHeapBytes);
    JS_SetMaxStackSize(runtime, kStackBytes / 2);
    JS_UpdateStackTop(runtime);
    JS_SetHostPromiseRejectionTracker(runtime, rejection, nullptr);
    ctx = JS_NewContext(runtime);
  }
  if (!ctx) {
    if (runtime) JS_FreeRuntime(runtime);
    exit_code = fail("Not enough memory for the service's JavaScript.");
    network::stop();
    return;
  }
  ps5_react_install_host_api(ctx);
  install_globals(ctx);
  JSValue loaded = JS_Eval(ctx, reinterpret_cast<const char*>(kServiceBundle), kServiceBundleSize, "service.js", JS_EVAL_TYPE_GLOBAL);
  const bool ok = !JS_IsException(loaded);
  JS_FreeValue(ctx, loaded);
  if (ok) { stage("service ready"); answer_launcher("ready new"); }
  else {
    // The launcher gets one line; the log has the stack.
    const std::string error = take_exception(ctx);
    service::log(error.c_str());
    exit_code = fail("service.js: " + error.substr(0, error.find('\n')));
  }
  while (ok && !stopping && !ps5_react_exit_requested()) {
    run_timers(ctx);
    run_jobs(runtime, ctx);
    service::tick();
    usleep(10'000);
  }
  // Native workers stop, keeping their checkpoints, before the lock is released to a next instance.
  stage("service stopping");
  browser_capture::stop();
  archives::stop();
  packages::stop();
  link_install::stop();  // Before the network it reads from.
  removals::stop();
  network::stop();
  for (auto& [id, timer] : timers) free_timer(ctx, timer);
  timers.clear();
  report_rejections(ctx, false);
  JS_FreeContext(ctx);
  JS_FreeRuntime(runtime);
  service::log("service stopped");
}

// Shared with the title, which may run as another user; only a folder made here gets its mode.
bool shared_directory(const std::string& path) {
  for (std::size_t at = path.find('/', 1);; at = path.find('/', at + 1)) {
    const std::string part = path.substr(0, at);
    if (mkdir(part.c_str(), 0777) == 0) (void)chmod(part.c_str(), 0777);
    else if (errno != EEXIST) return false;
    if (at == std::string::npos) return true;
  }
}

// Files other builds wrote out, each a copy of the helpers and locales. Only the lock's owner does this.
void remove_old_resources() {
  std::vector<std::string> names;
  host::read_dir(service::data.c_str(), [](const char* name, void* user) {
    if (!std::strncmp(name, kResourcePrefix, std::strlen(kResourcePrefix)))
      static_cast<std::vector<std::string>*>(user)->push_back(name);
  }, &names);
  for (const auto& name : names)
    if (service::data + "/" + name != service::resources) (void)removals::remove_tree(service::data + "/" + name, true);
}

// The launcher's "PRS1" line. Read in full: closing the connection on unread input would reset it and
// could lose the answer. A start without it (the ELF sent by hand) is served all the same.
void read_request() {
  char byte = 0;
  pollfd input{STDIN_FILENO, POLLIN, 0};
  while (byte != '\n' && poll(&input, 1, 1000) > 0 && read(STDIN_FILENO, &byte, 1) == 1) {}
}
}

int main() {
  started = clock_ms();
  std::signal(SIGPIPE, SIG_IGN);
  for (const int signal : {SIGTERM, SIGINT, SIGHUP}) std::signal(signal, [](int) { stopping = 1; });
  umask(0);
  read_request();
  service::data = service::console_path("/data/ps5-react/" PS5_REACT_TITLE "/service");
  service::resources = service::data + "/" + kResourcePrefix + std::string(kServiceIdentity).substr(0, 16);
  if (!shared_directory(service::data)) return fail(std::string("Cannot create the service folder: ") + std::strerror(errno));
  // The kernel holds the lock for this process's life and releases it however the process ends, so
  // neither a stale file nor a missed heartbeat can let two services run. The loser touches nothing.
  const std::string lock_path = service::data + "/owner.lock";
  const int lock = open(lock_path.c_str(), O_CREAT | O_RDWR | O_CLOEXEC, 0666);
  if (lock < 0) return fail(std::string("Cannot open the service lock (uid ") + std::to_string(getuid()) + "): " + std::strerror(errno));
  if (flock(lock, LOCK_EX | LOCK_NB)) {
    if (errno != EWOULDBLOCK) return fail(std::string("Cannot take the service lock: ") + std::strerror(errno));
    answer_launcher("ready existing");
    return 0;
  }
  stage(std::string("service ") + std::string(kServiceIdentity).substr(0, 16) + " pid " + std::to_string(getpid()) + " owns the lock");
  remove_old_resources();
  if (!shared_directory(service::data + "/data") || !shared_directory(service::data + "/tmp") ||
      !service::prepare_resource("certs/cacert.pem"))
    return fail(std::string("Cannot write the service's files; check free space: ") + std::strerror(errno));
  if (!network::start()) return fail("Cannot start networking; see service.log.");
  WorkerThread worker;
  if (!worker.start(run_script, kStackBytes)) { network::stop(); return fail("Cannot start the service thread."); }
  worker.join();
  close(lock);
  return exit_code;
}
