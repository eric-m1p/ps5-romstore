// Copyright (C) 2026 half144 and PS5 React contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// Additional attribution term: see LICENSE-ATTRIBUTION.
#include "../native/ps5/title_folder.cpp"
#include <cassert>
#include <cstdlib>
#include <string>

namespace {
std::string root, refused;
bool takes_files(const char* folder) { return refused != folder; }
void put(const std::string& path, const char* text) {
  FILE* file = std::fopen(path.c_str(), "wb");
  assert(file);
  std::fputs(text, file);
  std::fclose(file);
}
std::string get(const std::string& path) {
  FILE* file = std::fopen(path.c_str(), "rb");
  if (!file) return "";
  char text[64] = {};
  const auto count = std::fread(text, 1, sizeof text - 1, file);
  std::fclose(file);
  return std::string(text, count);
}
std::string build(const char* name) {
  const std::string parent = root + "/" + name, title = parent + "/PPSA99058";
  assert(mkdir(parent.c_str(), 0755) == 0 && mkdir(title.c_str(), 0755) == 0);
  for (const char* sub : {"/pandora", "/service"}) assert(mkdir((title + sub).c_str(), 0755) == 0);
  put(title + "/pandora/settings.json", "kept");
  put(title + "/pandora/downloads.json", "queued");
  put(title + "/service/service.log", "old");
  return title;
}
}

int main() {
  char pattern[] = "/tmp/title-folder-XXXXXX";
  root = mkdtemp(pattern);
  struct stat info;

  std::string title = build("open");
  title_folder::open_permissions(title);
  assert(stat((title + "/service").c_str(), &info) == 0 && (info.st_mode & 0777) == 0777);
  assert(stat((title + "/pandora/settings.json").c_str(), &info) == 0 && (info.st_mode & 0777) == 0666);
  assert(title_folder::healthy(title, takes_files));
  assert(title_folder::healthy(root + "/missing", takes_files));

  title = build("repair");
  refused = title + "/service";
  assert(!title_folder::healthy(title, takes_files));
  refused.clear();
  assert(title_folder::repair(title, takes_files));
  assert(get(title + "/pandora/settings.json") == "kept");
  assert(get(title + "/pandora/downloads.json") == "queued");
  assert(get(title + ".old/service/service.log") == "old");
  assert(lstat((title + "/service").c_str(), &info) != 0);

  // Neither the folder nor its parent takes files afterwards: nothing moves.
  title = build("refused");
  assert(!title_folder::repair(title, [](const char*) { return false; }));
  assert(get(title + "/service/service.log") == "old");
  assert(lstat((title + ".old").c_str(), &info) != 0);

  // The parent is renewed only when the title is alone in it.
  title = build("parent");
  static std::string only_title;
  only_title = title;
  assert(title_folder::repair(title, [](const char* folder) { return only_title != folder; }));
  assert(get(title + "/pandora/settings.json") == "kept");
  assert(get(root + "/parent.old/PPSA99058/service/service.log") == "old");

  title = build("shared");
  assert(mkdir((root + "/shared/PPSA00000").c_str(), 0755) == 0);
  only_title = title;
  assert(!title_folder::repair(title, [](const char* folder) { return only_title != folder; }));
  assert(get(title + "/service/service.log") == "old");

  return std::system(("rm -rf '" + root + "'").c_str()) == 0 ? 0 : 1;
}
