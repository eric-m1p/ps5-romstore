// Copyright (C) 2026 Overdrive contributors
// Copyright (C) 2026 half144 and PS5 React contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// Additional attribution term: see LICENSE-ATTRIBUTION.
// Adapted from the Overdrive independent service (native/service).
//
// The host:: functions and native module hooks of the headless service. On the PS5 it is a payload: it sees
// the console's whole filesystem and must not count on the title's sandbox mounts, which go when the app
// closes. Elsewhere it is built only for tools/test_service.py.
#include "platform.hpp"
#include "archives.hpp"
#include "async_log.hpp"
#include "host_api.hpp"
#include "network.hpp"
#include "storage_stats.hpp"
#include <cerrno>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <dirent.h>
#include <mutex>
#include <sys/stat.h>
#include <unistd.h>
#ifdef PROSPERO
#include "payload_loader.hpp"
#include "system_language.hpp"
#include <sys/mount.h>
#include <sys/sysctl.h>
extern "C" {
int sceSystemServiceLaunchWebBrowser(const char*, void*);
int sceSystemServicePowerTick(void);
int sceSystemServiceParamGetInt(int, int*);
int sceKernelSendNotificationRequest(int, void*, std::size_t, int);
int sceNetInit(void);
int sceNetTerm(void);
int sceNetPoolCreate(const char*, int, int);
int sceNetPoolDestroy(int);
}
// zstd's optional tracing hooks, which its archive leaves to the program. Defined here, as the title's
// compat.c does, so that starting does not rest on how a loader treats a missing symbol; 0 is "not traced".
extern "C" unsigned long long ZSTD_trace_decompress_begin(const void*) { return 0; }
extern "C" void ZSTD_trace_decompress_end(unsigned long long, const void*) {}
#else
#include <sys/statvfs.h>
#endif

namespace service {
std::string data, resources;
namespace {
std::mutex log_guard;
constexpr off_t kMaxLogBytes = 512 * 1024;
constexpr std::size_t kMaxLineBytes = 4096;
bool awake = false;
std::time_t next_power_tick = 0;

// Download links carry signatures and headers carry keys; the log is sent to other people.
void redact(std::string& text, const char* marker, bool keep_marker, const char* ends, const char* label) {
  for (std::size_t at = 0; (at = text.find(marker, at)) != std::string::npos;) {
    if (keep_marker) at += std::strlen(marker);
    auto end = text.find_first_of(ends, at);
    if (end == std::string::npos) end = text.size();
    text.replace(at, end - at, label);
    at += std::strlen(label);
  }
}
}

void log(const char* line) {
  std::string text = line;
  if (text.size() > kMaxLineBytes) text.resize(kMaxLineBytes);
  for (const char* scheme : {"https://", "http://"}) redact(text, scheme, false, " \t\r\n\"'<>)", "[link]");
  for (const char* key : {"Bearer ", "token=", "password=", "Cookie: "}) redact(text, key, true, " \t\r\n\"'&,}", "[redacted]");
  std::lock_guard lock(log_guard);
  const std::string path = data + "/service.log";
  struct stat st{};
  if (stat(path.c_str(), &st) == 0 && st.st_size > kMaxLogBytes) std::rename(path.c_str(), (path + ".1").c_str());
  if (FILE* file = std::fopen(path.c_str(), "a")) {
    std::fprintf(file, "%lld %s\n", static_cast<long long>(std::time(nullptr)), text.c_str());
    std::fclose(file);
  }
}

void tick() {
  const std::time_t now = std::time(nullptr);
  if (!awake || now < next_power_tick) return;
  next_power_tick = now + 30;
#ifdef PROSPERO
  static bool reported = false;
  if (const int result = sceSystemServicePowerTick(); result != 0 && !reported) {
    reported = true;
    async_log::write("sceSystemServicePowerTick=0x%08x", static_cast<unsigned>(result));
  }
#endif
}

std::string console_path(const std::string& path) {
#ifndef PROSPERO
  if (const char* root = std::getenv("PS5_REACT_SERVICE_ROOT")) return root + path;
#endif
  return path;
}
}

namespace async_log {
bool start() { return true; }
void stop() {}
void write(const char* format, ...) {
  char text[1024];
  va_list args;
  va_start(args, format);
  std::vsnprintf(text, sizeof text, format, args);
  va_end(args);
  service::log(text);
}
}

namespace host {
// The desktop test build says so too: it runs the script's console branches.
const char* platform_name() { return "ps5"; }

bool resolve_path(const char* path, char* out, std::size_t size) {
  if (path[0] != '/') return false;
  for (const char* part = path; part; part = std::strchr(part + 1, '/'))
    if (part[1] == '.' && part[2] == '.' && (part[3] == '/' || part[3] == '\0')) return false;
  const std::string input = path;
  std::string real;
  const auto under = [&](const char* root, const std::string& target) {
    const std::size_t length = std::strlen(root);
    if (input.compare(0, length, root) || (input.size() > length && input[length] != '/')) return false;
    real = target + input.substr(length);
    return true;
  };
  if (under("/app0", service::resources)) {
    std::string name = input.size() > 6 ? input.substr(6) : "";
    while (!name.empty() && name.back() == '/') name.pop_back();
    if (!service::prepare_resource(name)) return false;
  } else if (!under("/download0", service::data + "/data") && !under("/temp0", service::data + "/tmp") &&
             !under("/cache0", service::data + "/tmp")) {
    real = service::console_path(input);
  }
  if (real.size() >= size) return false;
  std::memcpy(out, real.c_str(), real.size() + 1);
  return true;
}

bool read_dir(const char* real_path, void (*visit)(const char*, void*), void* user) {
  const std::string path = real_path;
  if (path == service::resources || path.starts_with(service::resources + "/")) {
    std::string name = path.size() > service::resources.size() ? path.substr(service::resources.size() + 1) : "";
    while (!name.empty() && name.back() == '/') name.pop_back();
    if (!service::prepare_resource(name, true)) return false;
  }
  DIR* directory = opendir(real_path);
  if (!directory) return false;
  errno = 0;
  while (const dirent* entry = readdir(directory)) {
    if (std::strcmp(entry->d_name, ".") && std::strcmp(entry->d_name, "..")) visit(entry->d_name, user);
    errno = 0;
  }
  const int error = errno;
  closedir(directory);
  errno = error;
  return error == 0;
}

int list_mounts(MountEntry* mounts, int max) {
  int count = 0;
  const auto add = [&](const std::string& path) {
    MountEntry entry;
#ifdef PROSPERO
    struct statfs info{};
    if (statfs(path.c_str(), &info)) return;
    // An empty /mnt/usbN folder answers with the filesystem around it: only a mount's own record counts.
    if (path != "/data" && path != std::string(info.f_mntonname, strnlen(info.f_mntonname, sizeof info.f_mntonname))) return;
    std::snprintf(entry.device, sizeof entry.device, "%.*s", static_cast<int>(sizeof info.f_mntfromname), info.f_mntfromname);
    std::snprintf(entry.path, sizeof entry.path, "%.*s", static_cast<int>(sizeof info.f_mntonname), info.f_mntonname);
    std::snprintf(entry.type, sizeof entry.type, "%.*s", static_cast<int>(sizeof info.f_fstypename), info.f_fstypename);
#else
    struct stat st{};
    if (stat(service::console_path(path).c_str(), &st) || !S_ISDIR(st.st_mode)) return;
    std::snprintf(entry.device, sizeof entry.device, "%lld", static_cast<long long>(st.st_dev));
    std::snprintf(entry.path, sizeof entry.path, "%s", path.c_str());
#endif
    storage::append_unique(mounts, max, count, entry);
  };
  add("/data");
  for (const char* drive : {"/mnt/usb", "/mnt/ext"})
    for (int i = 0; i < 8; ++i) add(drive + std::to_string(i));
  if (!count) { errno = EACCES; return -1; }
  return count;
}

bool disk_usage(const char* real_path, double& total, double& free) {
#ifdef PROSPERO
  struct statfs info{};
  if (statfs(real_path, &info)) return false;
  const std::uint64_t block = info.f_bsize;
#else
  struct statvfs info{};
  if (statvfs(real_path, &info)) return false;
  const std::uint64_t block = info.f_frsize;
#endif
  if (storage::disk_bytes(block, info.f_blocks, static_cast<std::int64_t>(info.f_bavail), total, free)) return true;
  errno = EIO;
  return false;
}

void trace(const char*) {}

bool arrange_relaunch(char* error, std::size_t size) {
  std::snprintf(error, size, "the service cannot start itself; the app calls Packages.startService");
  return false;
}

bool launch_title(const char*, char* error, std::size_t size) {
  std::snprintf(error, size, "the service cannot start other titles; the app calls Launch.title");
  return false;
}

// What the queue needs: the language of its messages and the console's identity, the same OpenPSID the
// title reads. The rest stays unknown.
void device_info(DeviceInfo& info) {
#ifdef PROSPERO
  int language = -1;
  if (sceSystemServiceParamGetInt(kSystemParamLanguage, &language) == 0)
    std::snprintf(info.language, sizeof info.language, "%s", language_tag(language));
  std::uint8_t id[16] = {};
  std::size_t size = sizeof id;
  bool known = false;
  if (sysctlbyname("machdep.openpsid", id, &size, nullptr, 0) == 0 && size == sizeof id)
    for (const std::uint8_t byte : id) known |= byte != 0;
  if (known) for (int i = 0; i < 16; ++i) std::snprintf(info.console_id + i * 2, 3, "%02x", id[i]);
#else
  (void)info;
#endif
}

bool foreground_user(User&) { return false; }
int logged_in_users(User*, int) { return 0; }

bool notify(const char* message, const char* sub_message) {
#ifdef PROSPERO
  // The app host's request: the message sits 45 bytes in.
  struct { char reserved[45]; char message[3075]; } request{};
  std::snprintf(request.message, sizeof request.message, *sub_message ? "%s\n%s" : "%s", message, sub_message);
  return sceKernelSendNotificationRequest(0, &request, sizeof request, 0) == 0;
#else
  (void)message; (void)sub_message;
  return false;
#endif
}

bool open_url(const char* url) {
  if (std::strncmp(url, "http://", 7) != 0 && std::strncmp(url, "https://", 8) != 0) return false;
#ifdef PROSPERO
  return sceSystemServiceLaunchWebBrowser(url, nullptr) == 0;
#else
  return false;
#endif
}

void set_light_bar(std::uint8_t, std::uint8_t, std::uint8_t) {}
void reset_light_bar() {}
void vibrate(float, float) {}
void keep_awake(bool enabled) { service::awake = enabled; service::next_power_tick = 0; }
}

namespace network {
namespace {
std::string certificates;
#ifdef PROSPERO
int pool = -1;
bool initialized = false;
#endif
}
bool platform_start(std::string& error) {
  // Mozilla's roots, packaged with the service: the app's merged store is in its cache, which it may clear.
  certificates = service::resources + "/certs/cacert.pem";
  if (access(certificates.c_str(), R_OK)) { error = "cannot read the certificate bundle"; return false; }
#ifdef PROSPERO
  initialized = sceNetInit() == 0;
  pool = sceNetPoolCreate("pandora-service", 1024 * 1024, 0);
  if (pool < 0) {
    async_log::write("sceNetPoolCreate=0x%08x", static_cast<unsigned>(pool));
    platform_stop();
    error = "cannot create the libSceNet pool";
    return false;
  }
#endif
  return true;
}
void platform_stop() {
#ifdef PROSPERO
  if (pool >= 0) sceNetPoolDestroy(pool);
  if (initialized) sceNetTerm();
  pool = -1;
  initialized = false;
#endif
}
const char* ca_path() {
#ifndef PROSPERO
  if (const char* path = std::getenv("NETWORK_TEST_CA")) return path;
#endif
  return certificates.c_str();
}
void platform_log(const char* line) { service::log(line); }
}

namespace archives {
bool list_directory(const char* path, void (*visit)(const char*, void*), void* user) { return host::read_dir(path, visit, user); }
void trace(const char* step, const char*) { async_log::write("archive %s", step); }
// No renderer or image cache shares this process, but a game may be running beside it.
std::size_t pipeline_bytes() { return 8 * 1024 * 1024; }
bool hold_memory(bool) { return true; }
bool downloading() { return network::downloading(); }
bool download_progress(const std::string& path, std::uint64_t& prefix, std::uint64_t& total) {
  return network::progress_of(path, prefix, total);
}
bool fetch_range(const std::string& url, const std::vector<std::string>& headers, std::uint64_t offset, std::uint64_t length,
                 std::string& out, std::string& error, const std::atomic<bool>& cancelled) {
  return network::fetch_range(url, headers, offset, length, out, error, &cancelled);
}
#ifdef PROSPERO
// As the title does (native/ps5/native_host.cpp); payload_loader reads the service's own copy of the ELF.
int start_rar_worker(const std::string& request, std::string& error) {
  const int socket = payload_loader::send("rar-extract.elf", request, 5'000'000, "Archives.extract", error);
  if (socket >= 0) payload_loader::receive_timeout(socket, 250'000);
  return socket;
}
long read_rar_worker(int stream, char* data, std::size_t size) {
  const int count = payload_loader::receive(stream, data, size);
  return count < 0 ? -1 : count;
}
void cancel_rar_worker(int stream) { payload_loader::write(stream, "cancel\n", 7); }
bool tell_rar_worker(int stream, const std::string& line) { return payload_loader::write(stream, line.data(), line.size()); }
void close_rar_worker(int stream) { payload_loader::close(stream); }
#endif
}
