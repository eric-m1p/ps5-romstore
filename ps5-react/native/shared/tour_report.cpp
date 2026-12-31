// Copyright (C) 2026 half144 and PS5 React contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// Additional attribution term: see LICENSE-ATTRIBUTION.
#include "tour_report.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>

extern "C" {
#include "er_perf.h"
}

namespace {
// A frame that took this long missed a 60 Hz refresh.
constexpr std::uint32_t kMissedUs = 20000;
} // namespace

std::vector<std::string> TourReport::start(const char* path) {
  path_ = path;
  std::vector<std::string> lines;
  if (FILE* file = std::fopen(path, "rb")) {
    char line[384];
    while (std::fgets(line, sizeof line, file)) {
      line[std::strcspn(line, "\r\n")] = '\0';
      if (*line) lines.push_back(line);
    }
    std::fclose(file);
  }
  canvas_ran_last_ = !lines.empty() && lines.back().rfind("tour gpu ", 0) == 0;
  return lines;
}

void TourReport::frame(std::uint32_t gpu_us) {
  ERPerfFrame f;
  if (step_.empty() || !er_perf_get_last(&f)) return;
  const std::uint32_t js = f.phase_us[ER_PERF_PHASE_JS], layout = f.phase_us[ER_PERF_PHASE_LAYOUT],
                      raster = f.phase_us[ER_PERF_PHASE_RASTER], present = f.phase_us[ER_PERF_PHASE_PRESENT];
  frames_.push_back({f.frame_us, js + layout + raster + present, js, layout, raster, present, gpu_us});
}

std::string TourReport::mark(const char* name) {
  std::string line;
  if (!step_.empty() && !frames_.empty()) {
    const auto stat = [&](std::uint32_t Frame::* field, double q) {
      std::vector<std::uint32_t> values;
      for (const Frame& f : frames_) values.push_back(f.*field);
      const std::size_t at = std::min(values.size() - 1, static_cast<std::size_t>(static_cast<double>(values.size()) * q));
      std::nth_element(values.begin(), values.begin() + static_cast<std::ptrdiff_t>(at), values.end());
      return static_cast<double>(values[at]) / 1000.0;
    };
    const auto missed = std::count_if(frames_.begin(), frames_.end(), [](const Frame& f) { return f.total > kMissedUs; });
    // Missed frames whose JavaScript and layout alone filled the refresh: no renderer can save those.
    const auto react = std::count_if(frames_.begin(), frames_.end(),
                                     [](const Frame& f) { return f.total > kMissedUs && f.js + f.layout > 14000; });
    char text[384];
    std::snprintf(text, sizeof text,
                  "tour %s %s frames=%zu missed=%d react=%d | p95/max total=%.1f/%.1f work=%.1f/%.1f js=%.1f/%.1f"
                  " layout=%.1f/%.1f raster=%.1f/%.1f present=%.1f/%.1f gpu=%.1f/%.1f",
                  renderer_.c_str(), step_.c_str(), frames_.size(), int(missed), int(react), stat(&Frame::total, .95), stat(&Frame::total, 1),
                  stat(&Frame::work, .95), stat(&Frame::work, 1), stat(&Frame::js, .95), stat(&Frame::js, 1),
                  stat(&Frame::layout, .95), stat(&Frame::layout, 1), stat(&Frame::raster, .95), stat(&Frame::raster, 1),
                  stat(&Frame::present, .95), stat(&Frame::present, 1), stat(&Frame::gpu, .95), stat(&Frame::gpu, 1));
    line = text;
    if (FILE* file = std::fopen(path_.c_str(), "ab")) {
      std::fprintf(file, "%s\n", text);
      std::fclose(file);
    }
  }
  step_ = name;
  frames_.clear();
  return line;
}
