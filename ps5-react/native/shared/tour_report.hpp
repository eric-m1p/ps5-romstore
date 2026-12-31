// Copyright (C) 2026 half144 and PS5 React contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// Additional attribution term: see LICENSE-ATTRIBUTION.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

// Frame times of a scripted tour, one summary line per `mark:NAME` step (input_script.hpp), kept in a file
// across launches: a test deploy that renders with the GPU canvas on one launch and the software backend on
// the next ends with both in one log. Development only: hosts use it when a tour is asked for.
class TourReport {
public:
  // `path` keeps the lines. Returns the earlier launches' lines, to log.
  std::vector<std::string> start(const char* path);
  // Whether the launch before this one used the canvas; false on the first.
  bool canvas_ran_last() const { return canvas_ran_last_; }
  void set_renderer(const char* name) { renderer_ = name; }
  // Adds the frame er_perf just closed; `gpu_us` is 0 when unknown.
  void frame(std::uint32_t gpu_us);
  // Ends the step in progress and starts `name` (empty: none). Returns the ended step's line, or "".
  std::string mark(const char* name);

private:
  struct Frame { std::uint32_t total, work, js, layout, raster, present, gpu; };
  std::string path_, step_, renderer_ = "software";
  std::vector<Frame> frames_;
  bool canvas_ran_last_ = false;
};
