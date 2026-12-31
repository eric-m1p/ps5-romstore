// Copyright (C) 2026 Overdrive contributors
// Copyright (C) 2026 half144 and PS5 React contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// Additional attribution term: see LICENSE-ATTRIBUTION.
// Adapted from the Overdrive independent service (native/service).
#pragma once
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <string>
#include <sys/stat.h>

namespace service {
inline bool resource_directory(const std::string& path) {
  for (std::size_t at = 1; (at = path.find('/', at)) != std::string::npos; ++at)
    if (mkdir(path.substr(0, at).c_str(), 0700) && errno != EEXIST) return false;
  return mkdir(path.c_str(), 0700) == 0 || errno == EEXIST;
}

// `name` comes from the build's own list and `root` is private to this build's identity, so a file of the
// right size there is the right file: it only gets its final name once it is whole.
inline bool materialize_resource(const std::string& root, const char* name, const unsigned char* data, std::size_t size) {
  const std::string path = root + "/" + name;
  struct stat st{};
  if (stat(path.c_str(), &st) == 0 && S_ISREG(st.st_mode) && static_cast<std::size_t>(st.st_size) == size) return true;
  if (!resource_directory(path.substr(0, path.find_last_of('/')))) return false;
  const std::string temporary = path + ".tmp";
  FILE* file = std::fopen(temporary.c_str(), "wb");
  if (!file) return false;
  const bool written = std::fwrite(data, 1, size, file) == size;
  const bool closed = std::fclose(file) == 0;
  if (!written || !closed || chmod(temporary.c_str(), 0600) || std::rename(temporary.c_str(), path.c_str())) {
    std::remove(temporary.c_str());
    return false;
  }
  return true;
}
}
