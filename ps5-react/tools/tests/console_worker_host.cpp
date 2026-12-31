// Copyright (C) 2026 half144 and PS5 React contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// Additional attribution term: see LICENSE-ATTRIBUTION.
//
// The desktop's rar-extract process behind a stream that dies as the console's TCP socket does: the first write
// after the worker is gone is taken and lost, later ones fail, and every read finds nothing. With
// WORKER_STREAM_ENDS set, reads report the stream's end instead.
#define read_rar_worker desktop_read
#define tell_rar_worker desktop_tell
#include "../../native/desktop/rar_worker_process.cpp"
#include <utility>
#undef read_rar_worker
#undef tell_rar_worker

namespace archives {
long read_rar_worker(int stream, char* data, std::size_t size);
bool tell_rar_worker(int stream, const std::string& line);
}
namespace {
int lost_on = -1;  // The stream that already swallowed a write.
}
long archives::read_rar_worker(int stream, char* data, std::size_t size) {
  const long count = desktop_read(stream, data, size);
  if (count > 0) lost_on = -1;  // A new worker's, on the same descriptor number.
  return count || std::getenv("WORKER_STREAM_ENDS") ? count : -1;
}
bool archives::tell_rar_worker(int stream, const std::string& line) {
  if (desktop_tell(stream, line)) return true;
  return std::exchange(lost_on, stream) != stream;
}
