// fake-package <package> [<folder>]: converts, or only lists without a folder. Prints error, title, files, bytes,
// compressed and blocks inflated, skipped and the peak memory in KiB.
#include "fake_package.hpp"
#include <iostream>
#include <sys/resource.h>
int main(int argc, char** argv) {
  if (argc < 2) return 2;
  fake_package::Options options;
  options.package = argv[1];
  if (argc > 2) options.folder = argv[2]; else options.list_only = true;
  const auto result = fake_package::to_folder(options);
  std::cout << result.error << "\n" << result.title << "\n" << result.files << "\n" << result.bytes << "\n" << result.compressed << " " << result.inflated << "\n";
  for (const auto& name : result.skipped) std::cout << name << " ";
  rusage use{};
  getrusage(RUSAGE_SELF, &use);
#ifdef __APPLE__
  use.ru_maxrss /= 1024;
#endif
  std::cout << "\n" << use.ru_maxrss << "\n";
  return !result.error.empty();
}
