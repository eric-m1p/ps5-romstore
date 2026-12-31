// Copyright (C) 2026 half144 and PS5 React contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// Additional attribution term: see LICENSE-ATTRIBUTION.
#include "host_api.hpp"
#include "payload_loader.hpp"
#include <cstdio>
#include <cstring>
#include <string>

// launcher.elf (native/ps5/payloads/launcher.c) starts another title for the foreground user.
// It answers "ok <app id hex>\n" once the launch call returned, or "fail <rc hex>\n".
bool host::launch_title(const char* title_id, char* error, std::size_t size) {
  std::string reason;
  const int socket = payload_loader::send("launcher.elf", std::string("LNC1\n") + title_id + "\n",
                                          8'000'000, "launch", reason);
  if (socket >= 0) {
    char answer[64] = {};
    const int count = payload_loader::receive(socket, answer, sizeof answer - 1);
    payload_loader::close(socket);
    if (count > 0 && !std::strncmp(answer, "ok", 2)) return true;
    if (count > 0) {
      std::string text(answer, static_cast<std::size_t>(count));
      while (!text.empty() && (text.back() == '\n' || text.back() == '\r')) text.pop_back();
      std::snprintf(error, size, "launcher refused: %s", text.c_str());
      return false;
    }
    reason = "launcher.elf did not answer";
  }
  std::snprintf(error, size, "%s", reason.c_str());
  return false;
}
