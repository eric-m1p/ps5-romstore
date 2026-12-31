// Copyright (C) 2026 half144 and PS5 React contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// Additional attribution term: see LICENSE-ATTRIBUTION.
#include "range_relay.hpp"
#include "digest.hpp"
#include "network.hpp"
#include "thread_name.hpp"
#include "worker_thread.hpp"
#include <algorithm>
#include <arpa/inet.h>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <curl/curl.h>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <optional>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

namespace range_relay {
namespace {
using Clock = std::chrono::steady_clock;
using std::chrono::milliseconds;
constexpr std::uint64_t head_bytes = 64 * 1024;
constexpr std::size_t max_clients = 8, max_request = 8 * 1024, send_chunk = 256 * 1024;
constexpr unsigned max_connections = 16;
constexpr std::size_t worker_stack = 1024 * 1024;
// A page the console takes this long to hand over means it is taking it from something else.
constexpr auto claim_limit = std::chrono::seconds(2);
// Ranges this long are the package's body, read in order: what follows them is fetched ahead.
constexpr std::uint64_t body_range = 1024 * 1024;
constexpr auto ahead_grace = std::chrono::seconds(3);
// A source silent this long while a request waits is reported; it goes on being asked.
constexpr auto silence_reported = std::chrono::seconds(20);

std::uint64_t since_ms(Clock::time_point then, Clock::time_point now) {
  return then == Clock::time_point{} ? 0 : static_cast<std::uint64_t>(std::chrono::duration_cast<milliseconds>(now - then).count());
}

std::string lower(std::string_view text) {
  std::string out(text);
  for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return out;
}

std::string_view trim(std::string_view text) {
  while (!text.empty() && std::strchr(" \t\r\n", text.front())) text.remove_prefix(1);
  while (!text.empty() && std::strchr(" \t\r\n", text.back())) text.remove_suffix(1);
  return text;
}

bool decimal(std::string_view text, std::uint64_t& value) {
  if (text.empty() || text.size() > 19) return false;
  value = 0;
  for (const char c : text) {
    if (c < '0' || c > '9') return false;
    value = value * 10 + static_cast<unsigned>(c - '0');
  }
  return true;
}

// The parts of an answer that say which bytes of which file it carries.
struct Answer {
  long status = 0;
  std::uint64_t first = 0, last = 0, total = 0, retry_after = 0;
  bool ranged = false;
  std::string etag, last_modified, content_type, encoding;

  void header(std::string_view line) {
    if (line.starts_with("HTTP/")) { *this = {}; return; }  // A redirect's headers are not the file's.
    const auto colon = line.find(':');
    if (colon == std::string_view::npos) return;
    const std::string name = lower(line.substr(0, colon));
    const std::string_view value = trim(line.substr(colon + 1));
    if (name == "etag") etag = value;
    else if (name == "last-modified") last_modified = value;
    else if (name == "content-type") content_type = lower(value);
    else if (name == "content-encoding") encoding = lower(value);
    else if (name == "retry-after") decimal(value, retry_after);
    else if (name == "content-range" && lower(value.substr(0, 6)) == "bytes ") {
      const auto span = value.substr(6);
      const auto dash = span.find('-'), slash = span.find('/');
      ranged = dash != std::string_view::npos && slash != std::string_view::npos && dash < slash &&
               decimal(span.substr(0, dash), first) && decimal(span.substr(dash + 1, slash - dash - 1), last) &&
               decimal(span.substr(slash + 1), total);
    }
  }
  bool web_page() const { return content_type.starts_with("text/html") || content_type.starts_with("application/xhtml+xml"); }
};

std::size_t on_header(char* data, std::size_t size, std::size_t count, void* user) {
  static_cast<Answer*>(user)->header(std::string_view(data, size * count));
  return size * count;
}

bool link_gone(long status) { return status == 401 || status == 403 || status == 404 || status == 410; }

struct Reader {
  Answer answer;
  std::string body;
  std::size_t limit = 0;
  bool overflow = false;
};

bool read_range(CURL* curl, const std::string& url, const std::vector<std::string>& headers, std::uint64_t first, std::uint64_t last,
                const std::atomic<bool>& cancelled, Reader& out, std::string& error) {
  out = {};
  out.limit = static_cast<std::size_t>(last - first + 1);
  curl_easy_reset(curl);
  curl_slist* list = nullptr;
  for (const auto& header : headers) list = curl_slist_append(list, header.c_str());
  const std::string range = std::to_string(first) + "-" + std::to_string(last);
  bool ok = network::configure_transport(curl, url, headers.empty());
  ok = ok && curl_easy_setopt(curl, CURLOPT_RANGE, range.c_str()) == CURLE_OK;
  ok = ok && curl_easy_setopt(curl, CURLOPT_HTTPHEADER, list) == CURLE_OK;
  ok = ok && curl_easy_setopt(curl, CURLOPT_TIMEOUT, 45L) == CURLE_OK;
  ok = ok && curl_easy_setopt(curl, CURLOPT_HEADERDATA, &out.answer) == CURLE_OK;
  ok = ok && curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, on_header) == CURLE_OK;
  ok = ok && curl_easy_setopt(curl, CURLOPT_WRITEDATA, &out) == CURLE_OK;
  ok = ok && curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, +[](char* data, size_t size, size_t count, void* user) -> size_t {
    auto& reader = *static_cast<Reader*>(user);
    // A server that ignores the range sends the whole file: one block of it is enough to know.
    if (reader.body.size() + size * count > reader.limit) { reader.overflow = true; return 0; }
    reader.body.append(data, size * count);
    return size * count;
  }) == CURLE_OK;
  ok = ok && curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L) == CURLE_OK;
  ok = ok && curl_easy_setopt(curl, CURLOPT_XFERINFODATA, &cancelled) == CURLE_OK;
  ok = ok && curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, +[](void* user, curl_off_t, curl_off_t, curl_off_t, curl_off_t) -> int {
    return static_cast<const std::atomic<bool>*>(user)->load() ? 1 : 0;
  }) == CURLE_OK;
  const CURLcode result = ok ? curl_easy_perform(curl) : CURLE_FAILED_INIT;
  curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &out.answer.status);
  curl_slist_free_all(list);
  if (result != CURLE_OK && !out.overflow) { error = curl_easy_strerror(result); return false; }
  return true;
}

// The download speed limit, shared by the relay's connections.
class Budget {
public:
  void spend(std::size_t bytes) {
    const std::uint32_t rate = network::rate_cap();
    if (!rate) return;
    Clock::time_point until;
    {
      std::lock_guard lock(mutex_);
      const auto now = Clock::now();
      free_at_ = std::max(free_at_, now) + std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(double(bytes) / rate));
      until = free_at_;
    }
    if (const auto wait = until - Clock::now(); wait > milliseconds(1)) usleep(static_cast<useconds_t>(std::min<std::int64_t>(
        std::chrono::duration_cast<std::chrono::microseconds>(wait).count(), 900'000)));
  }
private:
  std::mutex mutex_;
  Clock::time_point free_at_{};
};

// One block of the file in memory. `filled` only grows while a worker holds it, so a reader may take the bytes
// under it without waiting for the rest.
struct Slot {
  char* data = nullptr;
  std::uint64_t begin = 0;
  std::size_t length = 0, filled = 0;
  bool used = false, fetching = false;
  unsigned readers = 0;
  std::uint64_t touched = 0;
};

// What one request of the installer's still needs.
struct Reading { std::uint64_t at = 0, end = 0; bool body = false; Clock::time_point waiting{}; };

class Relay {
public:
  bool open(const Options& options, std::string& error);
  void close();
  void set_source(const std::string& url, const std::vector<std::string>& headers);
  Snapshot snapshot();
  std::string address() const { return "http://127.0.0.1:" + std::to_string(port_) + path_; }

private:
  bool allocate(std::string& error);
  bool listen(std::string& error);
  void accept_loop();
  void serve(int client);
  bool answer(int client, const std::string& request);
  bool send_body(int client, std::uint64_t first, std::uint64_t last);
  bool send_all(int client, const char* data, std::size_t size);
  void fetch_loop(unsigned index);
  bool fetch(CURL* curl, Slot& slot, unsigned index);
  std::vector<std::uint64_t> wanted(Clock::time_point now) const;
  Slot* find(std::uint64_t begin);
  Slot* room(const std::vector<std::uint64_t>& keep);
  void delivered(std::uint64_t first, std::uint64_t end);
  static std::size_t on_body(char* data, std::size_t size, std::size_t count, void* user);
  static int on_progress(void* user, curl_off_t, curl_off_t, curl_off_t, curl_off_t);

  struct Fetching {
    Relay* relay = nullptr;
    Slot* slot = nullptr;
    CURL* curl = nullptr;
    Answer answer;
    unsigned generation = 0;
    bool checked = false, refused = false;
    std::string changed, doubted;
  };
  enum class Head { Same, Other, Unread };
  Head same_head(CURL* curl, const std::string& url, const std::vector<std::string>& headers);

  Options options_;
  std::string path_;
  std::uint16_t port_ = 0;
  int listener_ = -1;
  std::atomic<bool> stopping_{false};
  std::mutex mutex_;
  std::condition_variable grown_, work_, client_left_;
  std::vector<Slot> slots_;
  std::string head_;  // The first 64 KiB, asked for again and again.
  std::uint64_t clock_ = 0, block_ = 0, window_ = 0, fetched_ = 0;
  std::map<std::uint64_t, std::uint64_t> taken_;  // [first, end) ranges the installer has.
  std::uint64_t taken_bytes_ = 0;
  std::map<int, Reading> readings_;
  std::vector<int> clients_;
  unsigned requests_ = 0, active_ = 0, allowed_ = 1, failures_ = 0;
  // Where the body was last being read, kept a moment after a request ends so the next one finds it warm.
  std::uint64_t ahead_ = 0;
  Clock::time_point body_seen_{}, last_byte_{}, last_ask_{}, paused_until_{}, grown_at_{};
  std::string url_, location_;
  std::vector<std::string> headers_;
  unsigned generation_ = 0;
  std::string source_error_, fatal_;
  bool source_gone_ = false;
  // The source's own servers name the same file differently: the ETag and date say nothing any more.
  std::atomic<bool> validators_lie_{false};
  Budget budget_;
  std::deque<WorkerThread> workers_;
  WorkerThread accepting_;
};

bool Relay::allocate(std::string& error) {
  const std::uint64_t asked = std::max(options_.window_bytes, 2 * block_);
  for (unsigned share = 1; share <= 4; share *= 2) {
    const auto count = std::max<std::uint64_t>(2, asked / share / block_);
    slots_.assign(count, {});
    bool ok = true;
    const auto started = Clock::now();
    for (Slot& slot : slots_) {
      slot.data = static_cast<char*>(std::malloc(block_));
      if (!slot.data) { ok = false; break; }
      // Written now: a console short of memory must refuse here, not when a game is beside it.
      for (std::uint64_t at = 0; at < block_; at += 4096) static_cast<volatile char*>(slot.data)[at] = 0;
      if (Clock::now() - started > claim_limit) { ok = false; break; }
    }
    if (ok) { window_ = count * block_; return true; }
    for (Slot& slot : slots_) std::free(slot.data);
    slots_.clear();
    network::platform_log(("relay: no memory for a window of " + std::to_string(count * block_ >> 20) + " MiB").c_str());
  }
  error = "not enough free memory";
  return false;
}

bool Relay::listen(std::string& error) {
  const int fd = socket(AF_INET, SOCK_STREAM, 0);
  sockaddr_in address{};
  address.sin_family = AF_INET;
  address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);  // Never the network.
  address.sin_port = htons(options_.port);
  const int one = 1;
  if (fd >= 0) setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
  socklen_t size = sizeof address;
  if (fd < 0 || bind(fd, reinterpret_cast<sockaddr*>(&address), sizeof address) || ::listen(fd, 16) ||
      getsockname(fd, reinterpret_cast<sockaddr*>(&address), &size)) {
    error = "port " + std::to_string(options_.port) + " is not free: " + std::strerror(errno);
    if (fd >= 0) ::close(fd);
    return false;
  }
  listener_ = fd;
  port_ = ntohs(address.sin_port);
  options_.port = port_;  // Reopened after rest mode, it must be the same one.
  return true;
}

bool Relay::open(const Options& options, std::string& error) {
  options_ = options;
  block_ = std::clamp<std::uint64_t>(options.block_bytes, 256 * 1024, 16ull << 20);
  options_.connections = std::clamp(options.connections, 1u, max_connections);
  url_ = options.url; headers_ = options.headers;
  path_ = "/i/" + options.token + ".pkg";
  if (!options_.total) { error = "the file's size is unknown"; return false; }
  if (!allocate(error)) return false;
  if (!listen(error)) { close(); return false; }
  const unsigned connections = network::connection_cap(url_, options_.connections);
  allowed_ = std::min(connections, 4u);
  last_ask_ = last_byte_ = grown_at_ = Clock::now();
  bool ok = accepting_.start([this] { accept_loop(); }, worker_stack);
  for (unsigned i = 0; ok && i < connections; ++i) {
    workers_.emplace_back();
    ok = workers_.back().start([this, i] { fetch_loop(i); }, worker_stack);
    if (!ok) workers_.pop_back();
  }
  if (workers_.empty()) { error = "cannot start the relay's threads"; close(); return false; }
  network::platform_log(("relay: window of " + std::to_string(window_ >> 20) + " MiB, up to " + std::to_string(workers_.size()) +
                         " connections, " + std::to_string(options_.total) + " bytes").c_str());
  return true;
}

void Relay::close() {
  stopping_ = true;
  {
    std::unique_lock lock(mutex_);
    for (const int client : clients_) shutdown(client, SHUT_RDWR);
    grown_.notify_all();
    work_.notify_all();
  }
  accepting_.join();
  {
    std::unique_lock lock(mutex_);
    client_left_.wait(lock, [&] { return clients_.empty(); });
  }
  for (WorkerThread& worker : workers_) worker.join();
  workers_.clear();
  if (listener_ >= 0) ::close(listener_);
  listener_ = -1;
  for (Slot& slot : slots_) std::free(slot.data);
  slots_.clear();
  window_ = 0;
}

void Relay::set_source(const std::string& url, const std::vector<std::string>& headers) {
  std::lock_guard lock(mutex_);
  url_ = url; headers_ = headers;
  location_.clear(); source_error_.clear();
  source_gone_ = false;
  failures_ = 0;
  ++generation_;
  paused_until_ = {};
  last_byte_ = Clock::now();
  work_.notify_all();
}

Snapshot Relay::snapshot() {
  std::lock_guard lock(mutex_);
  const auto now = Clock::now();
  Snapshot out;
  out.running = !stopping_;
  out.port = port_;
  out.delivered = taken_bytes_;
  out.window = window_;
  out.fetched = fetched_;
  for (const Slot& slot : slots_) if (slot.used) out.buffered += slot.filled;
  out.connections = active_;
  out.requests = requests_;
  for (const auto& [client, reading] : readings_) out.waiting_ms = std::max(out.waiting_ms, since_ms(reading.waiting, now));
  out.idle_ms = readings_.empty() ? since_ms(last_ask_, now) : 0;
  out.source_error = source_error_;
  if (out.source_error.empty() && out.waiting_ms && now - last_byte_ > silence_reported) out.source_error = "the source sends nothing";
  out.source_gone = source_gone_;
  out.fatal = fatal_;
  return out;
}

// ---- The installer's side ----

void Relay::accept_loop() {
  name_thread("relay-accept");
  while (!stopping_) {
    pollfd waiting{listener_, POLLIN, 0};
    const int ready = listener_ >= 0 ? poll(&waiting, 1, 200) : -1;
    if (ready == 0) continue;
    const int client = ready > 0 ? accept(listener_, nullptr, nullptr) : -1;
    if (client < 0) {
      if (stopping_ || (ready > 0 && (errno == EINTR || errno == ECONNABORTED || errno == EAGAIN))) continue;
      // Rest mode leaves the listening socket dead (errno 163 on a console): it is opened again.
      if (listener_ >= 0) ::close(listener_);
      listener_ = -1;
      std::string error;
      if (!listen(error)) usleep(500'000);
      continue;
    }
    const int one = 1;
    setsockopt(client, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
#ifdef SO_NOSIGPIPE
    setsockopt(client, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one);
#endif
    {
      std::lock_guard lock(mutex_);
      // More than the installer ever opens. Refused by closing, which it takes as a dropped connection.
      if (clients_.size() >= max_clients) { ::close(client); continue; }
      clients_.push_back(client);
    }
    pthread_t thread;
    pthread_attr_t attributes;
    pthread_attr_init(&attributes);
    pthread_attr_setstacksize(&attributes, worker_stack);
    pthread_attr_setdetachstate(&attributes, PTHREAD_CREATE_DETACHED);
    auto* call = new std::pair<Relay*, int>(this, client);
    if (pthread_create(&thread, &attributes, +[](void* user) -> void* {
          const std::unique_ptr<std::pair<Relay*, int>> call(static_cast<std::pair<Relay*, int>*>(user));
          call->first->serve(call->second);
          return nullptr;
        }, call)) {
      delete call;
      std::lock_guard lock(mutex_);
      std::erase(clients_, client);
      ::close(client);
    }
    pthread_attr_destroy(&attributes);
  }
}

void Relay::serve(int client) {
  name_thread("relay-client");
  std::string pending;
  char buffer[2048];
  for (bool open = true; open && !stopping_;) {
    const auto end = pending.find("\r\n\r\n");
    if (end != std::string::npos) {
      const std::string request = pending.substr(0, end + 2);
      pending.erase(0, end + 4);
      open = answer(client, request);
      continue;
    }
    if (pending.size() > max_request) break;
    pollfd waiting{client, POLLIN, 0};
    if (poll(&waiting, 1, 250) == 0) continue;
    const ssize_t count = recv(client, buffer, sizeof buffer, 0);
    if (count <= 0) break;
    pending.append(buffer, static_cast<std::size_t>(count));
  }
  // Under the lock: close() still counts on every descriptor in the list being this relay's.
  std::lock_guard lock(mutex_);
  ::close(client);
  readings_.erase(client);
  std::erase(clients_, client);
  client_left_.notify_all();
}

bool Relay::send_all(int client, const char* data, std::size_t size) {
  while (size && !stopping_) {
    pollfd waiting{client, POLLOUT, 0};
    const int ready = poll(&waiting, 1, 250);
    if (ready == 0) continue;  // A paused installer keeps its connection and reads nothing.
#ifdef MSG_NOSIGNAL
    const ssize_t count = send(client, data, size, MSG_NOSIGNAL);
#else
    const ssize_t count = send(client, data, size, 0);
#endif
    if (count < 0 && errno == EINTR) continue;
    if (count <= 0) return false;
    data += count; size -= static_cast<std::size_t>(count);
    if (size) continue;
  }
  return size == 0;
}

std::string http_date(std::time_t when) {
  char text[64];
  std::tm parts{};
  gmtime_r(&when, &parts);
  // Not strftime: its names follow the locale.
  static const char* const days[] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
  static const char* const months[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
  std::snprintf(text, sizeof text, "%s, %02d %s %04d %02d:%02d:%02d GMT", days[parts.tm_wday], parts.tm_mday,
                months[parts.tm_mon], parts.tm_year + 1900, parts.tm_hour, parts.tm_min, parts.tm_sec);
  return text;
}

// One request; false when its connection is to be closed.
bool Relay::answer(int client, const std::string& request) {
  const auto line_end = request.find("\r\n");
  const std::string line = request.substr(0, line_end);
  const auto first_space = line.find(' '), second_space = line.find(' ', first_space + 1);
  if (first_space == std::string::npos || second_space == std::string::npos) return false;
  const std::string method = line.substr(0, first_space);
  std::string target = line.substr(first_space + 1, second_space - first_space - 1);
  // The console adds "?&product=...&serverIpAddr=...&r=..." to what it was given.
  target.resize(std::min(target.find('?'), target.size()));
  bool keep = line.substr(second_space + 1) != "HTTP/1.0";
  std::string range;
  for (std::size_t at = line_end + 2; at < request.size();) {
    const auto end = request.find("\r\n", at);
    const std::string_view header = std::string_view(request).substr(at, end - at);
    if (const auto colon = header.find(':'); colon != std::string_view::npos) {
      const std::string name = lower(header.substr(0, colon));
      if (name == "range") range = lower(trim(header.substr(colon + 1)));
      if (name == "connection" && lower(trim(header.substr(colon + 1))) == "close") keep = false;
    }
    at = end + 2;
  }
  const char* const connection = keep ? "keep-alive" : "close";
  const auto refuse = [&](const char* status, const std::string& extra = {}) {
    const std::string text = std::string("HTTP/1.1 ") + status + "\r\n" + extra + "Content-Length: 0\r\nDate: " +
                             http_date(std::time(nullptr)) + "\r\nConnection: " + connection + "\r\n\r\n";
    return send_all(client, text.data(), text.size()) && keep;
  };
  {
    std::lock_guard lock(mutex_);
    ++requests_;
    last_ask_ = Clock::now();
    if (!fatal_.empty()) return false;
  }
  const bool head = method == "HEAD";
  if (method != "GET" && !head) return refuse("405 Method Not Allowed", "Allow: GET, HEAD\r\n");
  // The "<content ID>.crc" beside the package lands here too: any other answer to it fails the install.
  if (target != path_) return refuse("404 Not Found");
  const std::uint64_t total = options_.total;
  std::uint64_t first = 0, last = total - 1;
  const bool ranged = range.starts_with("bytes=") && range.find(',') == std::string::npos;
  if (ranged) {
    const auto span = std::string_view(range).substr(6);
    const auto dash = span.find('-');
    std::uint64_t from = 0, to = 0;
    const bool has_from = dash != std::string_view::npos && decimal(span.substr(0, dash), from);
    const bool has_to = dash != std::string_view::npos && decimal(span.substr(dash + 1), to);
    if (has_from) { first = from; if (has_to) last = std::min(to, last); }
    else if (has_to && to) first = total - std::min(to, total);
    if ((!has_from && !(has_to && to)) || first >= total || last < first)
      return refuse("416 Range Not Satisfiable", "Content-Range: bytes */" + std::to_string(total) + "\r\n");
  }
  std::string text = ranged ? "HTTP/1.1 206 Partial Content\r\nContent-Range: bytes " + std::to_string(first) + "-" +
                                  std::to_string(last) + "/" + std::to_string(total) + "\r\n"
                            : std::string("HTTP/1.1 200 OK\r\n");
  // The date is fixed, the same for every part of one install.
  text += "Content-Type: application/octet-stream\r\nAccept-Ranges: bytes\r\nContent-Length: " + std::to_string(last - first + 1) +
          "\r\nDate: " + http_date(std::time(nullptr)) + "\r\nLast-Modified: " + http_date(1767225600) + "\r\nConnection: " + connection + "\r\n\r\n";
  // Sent before the bytes are there: the installer then waits for a body, not for an answer.
  if (!send_all(client, text.data(), text.size())) return false;
  return head || (send_body(client, first, last) && keep);
}

bool Relay::send_body(int client, std::uint64_t first, std::uint64_t last) {
  std::unique_lock lock(mutex_);
  Reading& reading = readings_[client];
  reading = {first, last + 1, last - first + 1 >= body_range, {}};
  if (reading.body) { ahead_ = last + 1; body_seen_ = Clock::now(); }
  work_.notify_all();
  bool ok = true;
  while (ok && reading.at < reading.end) {
    const std::uint64_t at = reading.at;
    if (at < head_.size()) {
      const std::string part = head_.substr(at, std::min<std::uint64_t>(head_.size() - at, reading.end - at));
      lock.unlock();
      ok = send_all(client, part.data(), part.size());
      lock.lock();
      if (ok) { delivered(at, at + part.size()); reading.at += part.size(); }
      continue;
    }
    Slot* const slot = find(at - at % block_);
    if (!slot || slot->begin + slot->filled <= at) {
      if (reading.waiting == Clock::time_point{}) reading.waiting = Clock::now();
      grown_.wait_for(lock, milliseconds(250));
      if (stopping_ || !fatal_.empty() || Clock::now() - reading.waiting > milliseconds(options_.hold_ms)) { ok = false; break; }
      // The installer may have hung up while nothing was being sent, to ask again.
      char byte;
      pollfd state{client, POLLIN, 0};
      if (poll(&state, 1, 0) > 0 && recv(client, &byte, 1, MSG_PEEK | MSG_DONTWAIT) == 0) ok = false;
      continue;
    }
    reading.waiting = {};
    const std::size_t offset = static_cast<std::size_t>(at - slot->begin);
    const std::size_t count = static_cast<std::size_t>(std::min<std::uint64_t>({slot->filled - offset, send_chunk, reading.end - at}));
    slot->touched = ++clock_;
    ++slot->readers;
    lock.unlock();
    ok = send_all(client, slot->data + offset, count);
    lock.lock();
    --slot->readers;
    if (!ok) break;
    delivered(at, at + count);
    reading.at += count;
    last_ask_ = Clock::now();
    if (reading.body) body_seen_ = last_ask_;
    work_.notify_all();  // A block may have become free, and the window has moved.
  }
  readings_.erase(client);
  work_.notify_all();
  return ok;
}

void Relay::delivered(std::uint64_t first, std::uint64_t end) {
  auto next = taken_.upper_bound(first);
  if (next != taken_.begin() && std::prev(next)->second >= first) {
    --next;
    first = next->first;
  }
  while (next != taken_.end() && next->first <= end) {
    end = std::max(end, next->second);
    taken_bytes_ -= next->second - next->first;
    next = taken_.erase(next);
  }
  taken_[first] = end;
  taken_bytes_ += end - first;
}

// ---- The source's side ----

Slot* Relay::find(std::uint64_t begin) {
  for (Slot& slot : slots_) if (slot.used && slot.begin == begin) return &slot;
  return nullptr;
}

// The blocks to hold, the most urgent first: what the open requests need next, taking turns, then what comes
// after the body range read last.
std::vector<std::uint64_t> Relay::wanted(Clock::time_point now) const {
  std::vector<std::uint64_t> out;
  const auto add = [&](std::uint64_t begin) { if (out.size() < slots_.size() && std::find(out.begin(), out.end(), begin) == out.end()) out.push_back(begin); };
  for (std::uint64_t step = 0; out.size() < slots_.size(); ++step) {
    bool more = false;
    for (const auto& [client, reading] : readings_) {
      const std::uint64_t at = std::max<std::uint64_t>(reading.at, reading.at < head_.size() ? head_.size() : 0);
      const std::uint64_t begin = at - at % block_ + step * block_;
      if (at < reading.end && begin < reading.end) { more = true; add(begin); }
    }
    if (!more) break;
  }
  if (now - body_seen_ < ahead_grace)
    for (std::uint64_t begin = ahead_ - ahead_ % block_; begin < options_.total && out.size() < slots_.size(); begin += block_) add(begin);
  return out;
}

// A slot for another block: a free one, else the one unused longest that nobody wants.
Slot* Relay::room(const std::vector<std::uint64_t>& keep) {
  Slot* best = nullptr;
  for (Slot& slot : slots_) {
    if (!slot.used) return &slot;
    if (slot.fetching || slot.readers || std::find(keep.begin(), keep.end(), slot.begin) != keep.end()) continue;
    if (!best || slot.touched < best->touched) best = &slot;
  }
  return best;
}

std::size_t Relay::on_body(char* data, std::size_t size, std::size_t count, void* user) {
  auto& fetching = *static_cast<Fetching*>(user);
  Relay& relay = *fetching.relay;
  Slot& slot = *fetching.slot;
  const std::size_t bytes = size * count;
  if (!fetching.checked) {
    fetching.checked = true;
    Answer& answer = fetching.answer;
    curl_easy_getinfo(fetching.curl, CURLINFO_RESPONSE_CODE, &answer.status);
    if (answer.status != 206) { fetching.refused = true; return 0; }
    const std::uint64_t first = slot.begin + slot.filled, last = slot.begin + slot.length - 1;
    const Options& expected = relay.options_;
    if (!answer.encoding.empty() && answer.encoding != "identity") fetching.changed = "it answers with an encoded body";
    else if (answer.web_page()) fetching.changed = "it answers with a web page";
    else if (!answer.ranged || answer.first != first || answer.last != last) fetching.refused = true;
    else if (answer.total != expected.total) fetching.changed = "its size changed";
    else if (relay.validators_lie_) {}
    else if (!expected.etag.empty() && !answer.etag.empty() && answer.etag != expected.etag) fetching.doubted = "its ETag changed";
    else if (expected.etag.empty() && !expected.last_modified.empty() && !answer.last_modified.empty() &&
             answer.last_modified != expected.last_modified) fetching.doubted = "its date changed";
    if (fetching.refused || !fetching.changed.empty() || !fetching.doubted.empty()) return 0;
  }
  if (bytes > slot.length - slot.filled) { fetching.refused = true; return 0; }
  relay.budget_.spend(bytes);
  // Only this worker writes the slot, past what readers may take.
  std::memcpy(slot.data + slot.filled, data, bytes);
  {
    std::lock_guard lock(relay.mutex_);
    slot.filled += bytes;
    relay.fetched_ += bytes;
    relay.last_byte_ = Clock::now();
    relay.failures_ = 0;
    if (!relay.source_gone_) relay.source_error_.clear();
    if (slot.begin == 0 && relay.head_.empty() && slot.filled >= std::min(head_bytes, relay.options_.total))
      relay.head_.assign(slot.data, std::min(head_bytes, relay.options_.total));
  }
  relay.grown_.notify_all();
  return bytes;
}

int Relay::on_progress(void* user, curl_off_t, curl_off_t, curl_off_t, curl_off_t) {
  auto& fetching = *static_cast<Fetching*>(user);
  Relay& relay = *fetching.relay;
  if (relay.stopping_) return 1;
  std::lock_guard lock(relay.mutex_);
  return fetching.generation != relay.generation_ ? 1 : 0;
}

// A package's first 64 KiB hold the digests of the rest: the same start is the same package. A source that does
// not give them just now says nothing about the file.
Relay::Head Relay::same_head(CURL* curl, const std::string& url, const std::vector<std::string>& headers) {
  Reader reader;
  std::string error;
  const std::uint64_t length = std::min(head_bytes, options_.total);
  if (options_.head_digest.empty()) return Head::Other;
  if (!read_range(curl, url, headers, 0, length - 1, stopping_, reader, error) || reader.answer.status != 206 || !reader.answer.ranged ||
      reader.answer.first != 0 || reader.answer.web_page()) return Head::Unread;
  if (reader.answer.total != options_.total) return Head::Other;
  if (reader.body.size() != length) return Head::Unread;
  integrity::Hash hash;
  hash.update(reader.body.data(), reader.body.size());
  return hash.finish() == options_.head_digest ? Head::Same : Head::Other;
}

// Fills `slot` from where it stands. True when it is whole.
bool Relay::fetch(CURL* curl, Slot& slot, unsigned index) {
  Fetching fetching;
  fetching.relay = this; fetching.slot = &slot; fetching.curl = curl;
  std::string url;
  std::vector<std::string> headers;
  bool redirected;
  {
    std::lock_guard lock(mutex_);
    redirected = !location_.empty();
    url = redirected ? location_ : url_;
    headers = headers_;
    fetching.generation = generation_;
  }
  // Keeps the connection of the last request; only the options start over.
  curl_easy_reset(curl);
  curl_slist* list = nullptr;
  for (const auto& header : headers) list = curl_slist_append(list, header.c_str());
  const std::string range = std::to_string(slot.begin + slot.filled) + "-" + std::to_string(slot.begin + slot.length - 1);
  bool ok = network::configure_transport(curl, url, headers.empty());
  ok = ok && curl_easy_setopt(curl, CURLOPT_RANGE, range.c_str()) == CURLE_OK;
  ok = ok && curl_easy_setopt(curl, CURLOPT_HTTPHEADER, list) == CURLE_OK;
  ok = ok && curl_easy_setopt(curl, CURLOPT_LOW_SPEED_TIME, 15L) == CURLE_OK;
  ok = ok && curl_easy_setopt(curl, CURLOPT_HEADERDATA, &fetching.answer) == CURLE_OK;
  ok = ok && curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, on_header) == CURLE_OK;
  ok = ok && curl_easy_setopt(curl, CURLOPT_WRITEDATA, &fetching) == CURLE_OK;
  ok = ok && curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, on_body) == CURLE_OK;
  ok = ok && curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L) == CURLE_OK;
  ok = ok && curl_easy_setopt(curl, CURLOPT_XFERINFODATA, &fetching) == CURLE_OK;
  ok = ok && curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, on_progress) == CURLE_OK;
  const CURLcode result = ok ? curl_easy_perform(curl) : CURLE_FAILED_INIT;
  Answer& answer = fetching.answer;
  curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &answer.status);
  char* effective = nullptr;
  long redirects = 0;
  curl_easy_getinfo(curl, CURLINFO_EFFECTIVE_URL, &effective);
  curl_easy_getinfo(curl, CURLINFO_REDIRECT_COUNT, &redirects);
  curl_slist_free_all(list);
  // Read now: the checks below reuse the handle.
  const std::string moved = redirects && effective ? effective : "";
  if (!fetching.doubted.empty() && !stopping_) {
    const Head head = same_head(curl, url, headers);
    if (head == Head::Same) {
      if (!validators_lie_.exchange(true)) network::platform_log("relay: the source's servers date the same file differently; going by its size and start");
      return false;
    }
    // Unread, the block is asked for again as after any failure, and the start with it.
    if (head == Head::Other && !stopping_) fetching.changed = fetching.doubted;
  }

  std::lock_guard lock(mutex_);
  const auto now = Clock::now();
  if (stopping_ || fetching.generation != generation_) return false;
  if (slot.filled == slot.length) {
    if (!moved.empty() && location_.empty()) location_ = moved;
    // Healthy: another connection a second, up to what the host takes.
    if (allowed_ < workers_.size() && now - grown_at_ > std::chrono::seconds(1)) { ++allowed_; grown_at_ = now; work_.notify_all(); }
    return true;
  }
  if (!fetching.changed.empty() && !redirected) {
    // Another file, or none. Bytes of two files must never meet in one install.
    if (fatal_.empty()) network::platform_log(("relay: the source is no longer the same file: " + fetching.changed).c_str());
    if (answer.web_page()) { source_gone_ = true; source_error_ = "the link gives a web page now"; }
    else fatal_ = "the file at the source changed: " + fetching.changed;
    grown_.notify_all();
    return false;
  }
  if (redirected && (link_gone(answer.status) || !fetching.changed.empty())) {
    // The address a redirect led to is short-lived: the link itself is asked again.
    location_.clear();
    return false;
  }
  ++failures_;
  if (link_gone(answer.status)) {
    if (failures_ >= 3) {
      source_gone_ = true;
      source_error_ = "the link stopped working (HTTP " + std::to_string(answer.status) + ")";
      network::platform_log(("relay: " + source_error_).c_str());
    }
    paused_until_ = std::max(paused_until_, now + milliseconds(500));
    return false;
  }
  if (answer.status == 429 || answer.status == 503) {
    // The host says how much it takes.
    allowed_ = std::max(1u, allowed_ / 2);
    grown_at_ = now + std::chrono::seconds(10);
    paused_until_ = std::max(paused_until_, now + std::chrono::seconds(std::clamp<std::uint64_t>(answer.retry_after, 1, 30)));
    source_error_ = "the source is busy (HTTP " + std::to_string(answer.status) + ")";
    return false;
  }
  if (answer.status == 200 && failures_ >= 3) { source_gone_ = true; source_error_ = "the source stopped answering byte ranges"; return false; }
  source_error_ = answer.status >= 400 ? "the source answers HTTP " + std::to_string(answer.status)
                                       : std::string(curl_easy_strerror(result));
  if (failures_ <= 3 || failures_ % 20 == 0)
    network::platform_log(("relay: connection " + std::to_string(index) + " failed: " + source_error_).c_str());
  if (failures_ > allowed_) {
    allowed_ = std::max(1u, allowed_ - 1);
    grown_at_ = now + std::chrono::seconds(5);
    paused_until_ = std::max(paused_until_, now + milliseconds(std::min(5000u, 250u << std::min(failures_ / std::max(1u, allowed_), 5u))));
  }
  return false;
}

void Relay::fetch_loop(unsigned index) {
  name_thread("relay-fetch");
  CURL* const curl = curl_easy_init();
  if (!curl) return;
  std::unique_lock lock(mutex_);
  while (!stopping_) {
    const auto now = Clock::now();
    Slot* mine = nullptr;
    if (fatal_.empty() && !source_gone_ && active_ < allowed_ && now >= paused_until_) {
      const auto blocks = wanted(now);
      for (const std::uint64_t begin : blocks) {
        Slot* slot = find(begin);
        if (slot && (slot->fetching || slot->filled == slot->length)) continue;
        if (!slot) {
          slot = room(blocks);
          if (!slot) break;
          slot->begin = begin;
          slot->length = static_cast<std::size_t>(std::min(block_, options_.total - begin));
          slot->filled = 0;
          slot->used = true;
          slot->touched = ++clock_;
        }
        mine = slot;
        break;
      }
    }
    if (!mine) { work_.wait_for(lock, milliseconds(200)); continue; }
    mine->fetching = true;
    ++active_;
    lock.unlock();
    const bool whole = fetch(curl, *mine, index);
    lock.lock();
    --active_;
    mine->fetching = false;
    // A block that got nothing leaves its place to whatever is wanted by then.
    if (!whole && !mine->filled && !mine->readers) mine->used = false;
    work_.notify_all();
    if (!whole && !stopping_) work_.wait_for(lock, milliseconds(50));
  }
  lock.unlock();
  curl_easy_cleanup(curl);
}

std::mutex guard;
std::unique_ptr<Relay> relay;
}

bool start(const Options& options, std::string& error) {
  std::lock_guard lock(guard);
  if (relay) { error = "another install is being served"; return false; }
  auto next = std::make_unique<Relay>();
  if (!next->open(options, error)) return false;
  relay = std::move(next);
  return true;
}

void set_source(const std::string& url, const std::vector<std::string>& headers) {
  std::lock_guard lock(guard);
  if (relay) relay->set_source(url, headers);
}

Snapshot snapshot() {
  std::lock_guard lock(guard);
  return relay ? relay->snapshot() : Snapshot{};
}

std::string url() {
  std::lock_guard lock(guard);
  return relay ? relay->address() : std::string();
}

void stop() {
  std::lock_guard lock(guard);
  if (!relay) return;
  const auto last = relay->snapshot();
  relay->close();
  relay.reset();
  network::platform_log(("relay: ended, " + std::to_string(last.delivered) + " bytes taken in " + std::to_string(last.requests) +
                         " requests, " + std::to_string(last.fetched) + " fetched").c_str());
}

// ---- Before an install ----

namespace {
std::uint64_t little(const std::string& bytes, std::size_t at) {
  std::uint64_t value = 0;
  for (int i = 7; i >= 0; --i) value = value << 8 | static_cast<unsigned char>(bytes[at + static_cast<std::size_t>(i)]);
  return value;
}
std::uint32_t big(const std::string& bytes, std::size_t at) {
  std::uint32_t value = 0;
  for (std::size_t i = 0; i < 4; ++i) value = value << 8 | static_cast<unsigned char>(bytes[at + i]);
  return value;
}

bool content_id_ok(const std::string& id) {
  static constexpr char pattern[] = "AA0000-AAAA00000_00-XXXXXXXXXXXXXXXX";
  if (id.size() != sizeof pattern - 1) return false;
  for (std::size_t i = 0; i < id.size(); ++i) {
    const char c = id[i];
    const bool letter = c >= 'A' && c <= 'Z', digit = c >= '0' && c <= '9';
    if (pattern[i] == 'A' ? !letter : pattern[i] == '0' ? !digit : pattern[i] == 'X' ? !(letter || digit) : c != pattern[i]) return false;
  }
  return true;
}
}

bool probe(const std::string& url, const std::vector<std::string>& headers, const std::atomic<bool>& cancelled,
           Probe& out, std::string& code, std::string& error, long& status) {
  CURL* const curl = curl_easy_init();
  struct Close { CURL* curl; ~Close() { curl_easy_cleanup(curl); } } close_after{curl};
  Reader reader;
  // Whether the answer is these bytes of a file `total` long.
  const auto read = [&](std::uint64_t first, std::uint64_t last) {
    if (!curl || !read_range(curl, url, headers, first, last, cancelled, reader, error)) {
      code = cancelled ? "cancelled" : "network";
      return false;
    }
    const Answer& answer = reader.answer;
    status = answer.status;
    if (status != 200 && status != 206) { code = "http"; error = "HTTP " + std::to_string(status); return false; }
    if (answer.web_page()) { code = "http"; error = "the link gives a web page, not the file"; return false; }
    if (status == 200 || reader.overflow || !answer.ranged || answer.first != first) { code = "range"; error = "the source does not answer byte ranges"; return false; }
    if (answer.last - answer.first + 1 != reader.body.size()) { code = "network"; error = "the answer was cut short"; return false; }
    return true;
  };
  if (!read(0, head_bytes - 1)) return false;
  out.total = reader.answer.total;
  out.etag = reader.answer.etag.starts_with("W/") ? std::string() : reader.answer.etag;
  out.last_modified = reader.answer.last_modified;
  const std::string head = reader.body;
  if (head.size() < 0x1000 || out.total < head.size()) { code = "package"; error = "the file is not a package"; return false; }
  integrity::Hash hash;
  hash.update(head.data(), head.size());
  out.head_digest = hash.finish();
  // As pkg_installer.c reads it: a PS5 package keeps the PS4-style header at the offset 0x58 names.
  std::string header = head;
  std::uint64_t at = 0;
  if (!head.compare(0, 4, "\x7F" "FIH")) {
    out.ps5 = true;
    at = little(head, 0x58);
    if (at > out.total || out.total - at < 0x100) { code = "package"; error = "the PS5 package is incomplete"; return false; }
    if (at + 0x100 > head.size()) {
      if (!read(at, at + 0xFF)) return false;
      header = reader.body;
      at = 0;
    }
  }
  const std::size_t base = static_cast<std::size_t>(at);
  if (header.compare(base, 4, "\x7F" "CNT")) { code = "package"; error = "the file is not a package"; return false; }
  out.content_id = header.substr(base + 0x40, 36);
  if (!content_id_ok(out.content_id)) { code = "package"; error = "the package names no valid content ID"; return false; }
  // Content type 0x1E is a delta patch; the flags name the other kinds of update.
  out.update = big(header, base + 0x74) == 0x1E || (big(header, base + 0x78) & 0x40300000u) != 0;
  // The installer reads the end early: a source that only pretends to know ranges is found out here.
  if (!read(out.total - 0x1000, out.total - 1)) return false;
  if (reader.answer.total != out.total) { code = "network"; error = "the source gives two different files"; return false; }
  return true;
}
}
