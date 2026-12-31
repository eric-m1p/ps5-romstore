// Copyright (C) 2026 half144 and PS5 React contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// Additional attribution term: see LICENSE-ATTRIBUTION.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

extern "C" {
#include "native_renderer.h"
}

// The engine's framebuffer kept on the GPU: a render backend that records the engine's draws as
// commands and replays them into a texture. Shapes, glyphs, images, gradients and opacity groups are
// rasterized by the GPU; anything else the engine still draws as pixel spans travels as pixels, in order.
// Damage, scroll moves and layers work as they do over the software framebuffer: only what a commit
// repaints is replayed, over the previous frame's pixels.
//
// Everything runs on the render thread, which owns the GL context. The caller owns that context.
class GpuCanvas {
public:
  struct Stats {
    std::uint32_t instances = 0, draws = 0, groups = 0, moves = 0;
    std::uint64_t payload_px = 0;   // pixels the CPU still computed and uploaded
    std::uint64_t covered_px = 0;   // pixels the GPU was asked to blend, groups and overdraw included
    std::uint64_t image_px = 0;     // image pixels uploaded for the first time
  };

  GpuCanvas() = default;
  GpuCanvas(const GpuCanvas&) = delete;
  GpuCanvas& operator=(const GpuCanvas&) = delete;
  // Creates the GL objects; false leaves nothing behind, and the caller uses the software backend.
  bool init(int width, int height);
  // Makes this the engine's backend. Like er_software_backend_init(), before any asset is registered.
  void install();
  // Replays what the engine recorded since the last call. Returns false on a GL error.
  bool flush();
  // The framebuffer: premultiplied RGBA, texture row 0 the top one.
  unsigned int texture() const { return texture_; }
  const Stats& last() const { return last_; }
  // Times the GPU's work between begin and end with GL_TIME_ELAPSED queries, read back frames later without
  // waiting. gpu_us() is the newest finished frame's time; it stays 0 where the driver never finishes one.
  void time_begin();
  void time_end();
  std::uint32_t gpu_us() const { return gpu_us_; }
  // The last flush as one log line, valid until the next call.
  const char* describe();
  // Bytes of GL storage held: targets, images, glyphs, streams.
  std::size_t gpu_bytes() const;
  void release();

private:
  enum Kind { solid, shape, glyph, pixels, image, gradient, group };
  struct Instance { float quad[4], head[4], color[4], box[4], radii[4], a[4], b[4]; };
  enum class OpType : std::uint8_t { draw, begin, end, move };
  struct Op {
    OpType type;
    bool blend;
    int first, count;           // instances
    int page;                   // pixel stream page, -1 when no instance reads one
    unsigned int image;         // image slice's buffer texture, 0 for none
    int slice_first, slice_rows;
    int rect[4], dx, dy, depth;
  };
  struct Image {
    int width = 0, height = 0, rows = 0;
    std::vector<unsigned int> buffers, textures;
    std::uint64_t drawn = 0;
  };
  struct Target { unsigned int texture = 0, framebuffer = 0; };

  Instance& push(Kind kind, const int visible[4], int page = -1, unsigned int image = 0, int slice_first = 0,
                 int slice_rows = 0, bool blend = true);
  // Drops the draws of the current target that an opaque draw over `visible` is about to hide.
  void bury(const int visible[4]);
  // Room for `count` texels in one page; returns where to write them, and the page and offset.
  std::uint32_t* stream(std::size_t count, int& page, int& offset);
  void rows(const void* src, int stride, float alpha, int x, int y, int w, int h);
  const Image* find_image(const ERCanvasImage& image);
  void free_images();
  bool target(int depth);
  bool draw_shape(std::uint32_t argb, const ERCanvasShape& s, const int visible[4]);
  bool draw_glyph(const std::uint8_t* bits, int bpp, int w, int h, int x, int y, std::uint32_t argb, const int visible[4]);
  bool draw_image(const ERCanvasImage& image, const int visible[4]);
  bool draw_gradient(const ERCanvasGradient& gradient, const int visible[4]);
  bool begin_group(const int visible[4]);
  void end_group(std::uint8_t alpha);

  int width_ = 0, height_ = 0, depth_ = 0, page_texels_ = 0;
  unsigned int program_ = 0, vao_ = 0, vbo_ = 0, texture_ = 0;
  std::size_t vbo_bytes_ = 0;
  std::vector<Target> targets_;            // [0] the framebuffer, then one per open group
  Target scratch_;                         // moves copy through it: GL cannot blit a texture onto itself
  std::vector<Instance> instances_;
  std::vector<Op> ops_;
  std::vector<int> group_rects_;
  struct Page { std::vector<std::uint32_t> texels; std::size_t used = 0; unsigned int buffer = 0, texture = 0; };
  std::vector<Page> pages_;
  // Glyph coverage, four 8-bit samples a texel, filled as glyphs are first drawn.
  std::vector<std::uint8_t> glyphs_;
  std::unordered_map<const void*, int> glyph_at_;
  std::size_t glyph_used_ = 0, glyph_sent_ = 0;
  unsigned int glyph_buffer_ = 0, glyph_texture_ = 0;
  std::unordered_map<std::string, Image> images_;
  std::size_t image_texels_ = 0;
  std::uint64_t frame_ = 0;
  Stats now_, last_;
  unsigned int queries_[6] = {};
  std::uint64_t query_begun_ = 0, query_read_ = 0;
  std::uint32_t gpu_us_ = 0;
  bool timing_ = false;
  char line_[256] = {};
  EmbeddedRenderBackend backend_ = {};
  EmbeddedRenderCanvas canvas_ = {};
};
