// Copyright (C) 2026 half144 and PS5 React contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// Additional attribution term: see LICENSE-ATTRIBUTION.
#include "gpu_canvas.hpp"
#include "damage_tracker.hpp"

#ifdef __APPLE__
#include <OpenGL/gl3.h>
#elif defined(PROSPERO)
#include <GL/glcorearb.h>
#else
#define GL_GLEXT_PROTOTYPES
#include <SDL2/SDL_opengl.h>
#endif

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <type_traits>

namespace {
// The PS5's limit for a buffer texture. Buffer textures hold all pixel data: a 2D texture upload there
// takes some thirty times longer (docs/HARDWARE.md).
constexpr int kPageTexels = 1048576;
constexpr int kMaxGroups = 4;
// Images no recent frame drew are freed, oldest first, past this many texels (64 MiB).
constexpr std::size_t kKeptImageTexels = 16u << 20;

// Targets are drawn upside down for GL (row 0 of the framebuffer is texture row 0), so gl_FragCoord is
// the engine's own pixel coordinate.
const char* vertex_source = R"(#version 410 core
layout(location = 0) in vec4 quad;
layout(location = 1) in vec4 head;
layout(location = 2) in vec4 tone;
layout(location = 3) in vec4 box;
layout(location = 4) in vec4 radii;
layout(location = 5) in vec4 a;
layout(location = 6) in vec4 b;
uniform vec2 size;
flat out vec4 f_head, f_tone, f_box, f_radii, f_a, f_b;
void main() {
  vec2 p = mix(quad.xy, quad.zw, vec2(float(gl_VertexID & 1), float(gl_VertexID >> 1)));
  gl_Position = vec4(p / size * 2.0 - 1.0, 0.0, 1.0);
  f_head = head; f_tone = tone; f_box = box; f_radii = radii; f_a = a; f_b = b;
}
)";

// The arithmetic follows the engine's software rasterizers (rrect.c, image_scaler.c, gradient.c): same
// coverage at the same pixel centres, same sample weights, same ordered dither.
const char* fragment_source = R"(#version 410 core
flat in vec4 f_head, f_tone, f_box, f_radii, f_a, f_b;
uniform samplerBuffer stream;
uniform samplerBuffer glyphs;
uniform samplerBuffer image;
uniform sampler2D group;
uniform ivec2 slice;
out vec4 color;

float corner(float r, float across, float down) {
  // across, down: pixels from the arc's centre to this pixel's centre, both positive in the corner.
  if (r <= 0.0 || down <= 0.0 || across <= 0.0) return 1.0;
  float half_width = floor(sqrt(max((r - 0.5) * (r - 0.5) - down * down, 0.0)) + 0.5);
  if (across < half_width) return 1.0;
  return clamp(r + 0.5 - length(vec2(across, down)), 0.0, 1.0);
}
float mask() {
  vec2 p = gl_FragCoord.xy - f_box.xy, q = f_box.zw - p;
  return min(min(corner(f_radii.x, f_radii.x - p.x, f_radii.x - p.y), corner(f_radii.y, f_radii.y - q.x, f_radii.y - p.y)),
             min(corner(f_radii.z, f_radii.z - q.x, f_radii.z - q.y), corner(f_radii.w, f_radii.w - p.x, f_radii.w - q.y)));
}
vec4 texel(ivec2 p) { return texelFetch(image, (p.y - slice.x) * int(f_head.z) + p.x).bgra; }
vec4 ramp(int i) {
  int at = int(f_head.z) + i * 2;
  vec4 lo = floor(texelFetch(stream, at) * 255.0 + 0.5), hi = floor(texelFetch(stream, at + 1) * 255.0 + 0.5);
  return vec4(hi.x + hi.y * 256.0, lo.z + lo.w * 256.0, lo.x + lo.y * 256.0, hi.z + hi.w * 256.0);
}
const float bayer[16] = float[16](0., 8., 2., 10., 12., 4., 14., 6., 3., 11., 1., 9., 15., 7., 13., 5.);

void main() {
  int kind = int(f_head.x);
  ivec2 at = ivec2(gl_FragCoord.xy);
  if (kind == 0) {
    color = f_tone;
  } else if (kind == 1) {
    color = f_tone * mask();
  } else if (kind == 2) {
    ivec2 p = at - ivec2(f_box.xy);
    int i = int(f_head.z) + p.y * int(f_box.z) + p.x;
    color = f_tone * texelFetch(glyphs, i >> 2)[i & 3];
  } else if (kind == 3) {
    ivec2 p = at - ivec2(f_box.xy);
    color = texelFetch(stream, int(f_head.z) + p.y * int(f_box.z) + p.x).bgra * f_head.y;
  } else if (kind == 4) {
    vec2 low = f_a.xy, high = f_a.xy + f_a.zw - 1.0;
    vec2 s = clamp(low + (gl_FragCoord.xy - f_b.xy) * f_a.zw / f_b.zw - 0.5, low, high);
    ivec2 i0 = ivec2(s), i1 = min(i0 + 1, ivec2(high));
    if (i0.y < slice.x || i0.y >= slice.x + slice.y) discard;
    vec2 t = floor((s - vec2(i0)) * 256.0 + 0.5) / 256.0;
    vec4 top = texel(i0), bottom = top;
    if (t.x > 0.0) top = mix(top, texel(ivec2(i1.x, i0.y)), t.x);
    if (t.y > 0.0) {
      bottom = texel(ivec2(i0.x, i1.y));
      if (t.x > 0.0) bottom = mix(bottom, texel(i1), t.x);
    } else bottom = top;
    color = mix(top, bottom, t.y);
    if (f_tone.a > 0.0) color = vec4(f_tone.rgb * color.a, color.a);
    color *= mask();
  } else if (kind == 5) {
    vec2 p = vec2(at) - f_box.xy;
    float i = f_b.w > 0.0 ? length(p - f_b.xy) * f_b.z : f_a.x + p.x * f_a.y + p.y * f_a.z;
    vec4 v = ramp(int(clamp(floor(i + 0.5), 0.0, f_a.w - 1.0)));
    float threshold = bayer[(at.y & 3) * 4 + (at.x & 3)] * 16.0 + 8.0;
    color = floor((v + threshold) / 256.0) / 255.0 * mask();
  } else {
    color = texelFetch(group, at, 0) * f_head.y;
  }
}
)";

GLuint compile(GLenum type, const char* source) {
  const GLuint shader = glCreateShader(type);
  glShaderSource(shader, 1, &source, nullptr);
  glCompileShader(shader);
  GLint ok = 0;
  glGetShaderiv(shader, GL_COMPILE_STATUS, &ok);
  if (ok) return shader;
  char log[2048] = {};
  glGetShaderInfoLog(shader, sizeof log, nullptr, log);
  std::fprintf(stderr, "GPU canvas shader: %s\n", log);
  glDeleteShader(shader);
  return 0;
}

void set(float (&out)[4], float x, float y, float z, float w) { out[0] = x; out[1] = y; out[2] = z; out[3] = w; }

void premultiplied(float (&out)[4], std::uint32_t argb) {
  const float a = float(argb >> 24) / 255.0f;
  set(out, float((argb >> 16) & 0xFF) / 255.0f * a, float((argb >> 8) & 0xFF) / 255.0f * a, float(argb & 0xFF) / 255.0f * a, a);
}

void outline(float (&box)[4], float (&radii)[4], const ERCanvasShape& s) {
  set(box, float(s.x), float(s.y), float(s.w), float(s.h));
  set(radii, float(s.tl), float(s.tr), float(s.br), float(s.bl));
}
} // namespace

bool GpuCanvas::init(int width, int height) {
  if (program_ || width <= 0 || height <= 0) return false;
  GLint texels = 0;
  glGetIntegerv(GL_MAX_TEXTURE_BUFFER_SIZE, &texels);
  page_texels_ = std::min<int>(texels, kPageTexels);
  if (page_texels_ < width) return false;
  width_ = width; height_ = height;
  const GLuint vertex = compile(GL_VERTEX_SHADER, vertex_source), fragment = compile(GL_FRAGMENT_SHADER, fragment_source);
  if (vertex && fragment) {
    program_ = glCreateProgram();
    glAttachShader(program_, vertex); glAttachShader(program_, fragment);
    glLinkProgram(program_);
    GLint linked = 0;
    glGetProgramiv(program_, GL_LINK_STATUS, &linked);
    if (!linked) { glDeleteProgram(program_); program_ = 0; }
  }
  if (vertex) glDeleteShader(vertex);
  if (fragment) glDeleteShader(fragment);
  if (!program_ || !target(0)) { release(); return false; }
  texture_ = targets_[0].texture;
  glClearColor(0, 0, 0, 1);
  glClear(GL_COLOR_BUFFER_BIT);
  glGenVertexArrays(1, &vao_);
  glGenBuffers(1, &vbo_);
  glBindVertexArray(vao_);
  glBindBuffer(GL_ARRAY_BUFFER, vbo_);
  for (int i = 0; i < 7; ++i) {
    glEnableVertexAttribArray(i);
    glVertexAttribDivisor(i, 1);
  }
  glBindVertexArray(0);
  glyphs_.resize(static_cast<std::size_t>(page_texels_) * 4);
  glGenBuffers(1, &glyph_buffer_);
  glGenTextures(1, &glyph_texture_);
  glBindBuffer(GL_TEXTURE_BUFFER, glyph_buffer_);
  glBufferData(GL_TEXTURE_BUFFER, static_cast<GLsizeiptr>(glyphs_.size()), nullptr, GL_DYNAMIC_DRAW);
  glBindTexture(GL_TEXTURE_BUFFER, glyph_texture_);
  glTexBuffer(GL_TEXTURE_BUFFER, GL_RGBA8, glyph_buffer_);
  glBindFramebuffer(GL_FRAMEBUFFER, 0);
  if (glGetError() != GL_NO_ERROR) { release(); return false; }
  return true;
}

// Leaves the target bound when it had to be created.
bool GpuCanvas::target(int depth) {
  while (int(targets_.size()) <= depth) {
    Target t;
    glGenTextures(1, &t.texture);
    glBindTexture(GL_TEXTURE_2D, t.texture);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, width_, height_, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    glGenFramebuffers(1, &t.framebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, t.framebuffer);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t.texture, 0);
    const bool ok = glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE && glGetError() == GL_NO_ERROR;
    if (!ok) {
      glDeleteFramebuffers(1, &t.framebuffer);
      glDeleteTextures(1, &t.texture);
      return false;
    }
    targets_.push_back(t);
  }
  return true;
}

void GpuCanvas::install() {
  backend_ = {};
  backend_.ctx = this;
  backend_.fill_rect = [](std::uint32_t argb, int x, int y, int w, int h, void* ctx) {
    if (argb >> 24 == 0) return;
    const int visible[4] = {x, y, w, h};
    if (argb >> 24 == 255) static_cast<GpuCanvas*>(ctx)->bury(visible);
    premultiplied(static_cast<GpuCanvas*>(ctx)->push(solid, visible).color, argb);
  };
  backend_.copy_rect = [](const void* src, int stride, int x, int y, int w, int h, void* ctx) {
    static_cast<GpuCanvas*>(ctx)->rows(src, stride, 1.0f, x, y, w, h);
  };
  backend_.blend_rect = [](const void* src, int stride, std::uint8_t alpha, int x, int y, int w, int h, void* ctx) {
    static_cast<GpuCanvas*>(ctx)->rows(src, stride, float(alpha) / 255.0f, x, y, w, h);
  };
  backend_.clear_rect = [](int x, int y, int w, int h, void* ctx) {
    const int visible[4] = {x, y, w, h};
    static_cast<GpuCanvas*>(ctx)->bury(visible);
    static_cast<GpuCanvas*>(ctx)->push(solid, visible, -1, 0, 0, 0, false);
  };
  backend_.move_rect = [](int sx, int sy, int w, int h, int dx, int dy, void* ctx) {
    auto& c = *static_cast<GpuCanvas*>(ctx);
    Op op{};
    op.type = OpType::move;
    op.rect[0] = sx; op.rect[1] = sy; op.rect[2] = w; op.rect[3] = h;
    op.dx = dx; op.dy = dy;
    c.ops_.push_back(op);
    ++c.now_.moves;
  };
  canvas_.shape = [](std::uint32_t argb, const ERCanvasShape* s, const int v[4], void* ctx) {
    return static_cast<GpuCanvas*>(ctx)->draw_shape(argb, *s, v);
  };
  canvas_.glyph = [](const std::uint8_t* bits, int bpp, int w, int h, int x, int y, std::uint32_t argb, const int v[4], void* ctx) {
    return static_cast<GpuCanvas*>(ctx)->draw_glyph(bits, bpp, w, h, x, y, argb, v);
  };
  canvas_.image = [](const ERCanvasImage* i, const int v[4], void* ctx) { return static_cast<GpuCanvas*>(ctx)->draw_image(*i, v); };
  canvas_.gradient = [](const ERCanvasGradient* g, const int v[4], void* ctx) {
    return static_cast<GpuCanvas*>(ctx)->draw_gradient(*g, v);
  };
  canvas_.group_begin = [](const int v[4], void* ctx) { return static_cast<GpuCanvas*>(ctx)->begin_group(v); };
  canvas_.group_end = [](std::uint8_t alpha, void* ctx) { static_cast<GpuCanvas*>(ctx)->end_group(alpha); };
  backend_.canvas = &canvas_;
  embedded_renderer_set_backend(&backend_);
}

GpuCanvas::Instance& GpuCanvas::push(Kind kind, const int v[4], int page, unsigned int image, int slice_first,
                                     int slice_rows, bool blend) {
  Op* op = ops_.empty() ? nullptr : &ops_.back();
  const bool joins = op && op->type == OpType::draw && op->blend == blend && (page < 0 || op->page < 0 || op->page == page) &&
                     (!image || !op->image || (op->image == image && op->slice_first == slice_first)) && kind != group;
  if (!joins) {
    Op next{};
    next.type = OpType::draw;
    next.blend = blend;
    next.first = int(instances_.size());
    next.page = -1;
    next.depth = depth_ + 1; // the group a `group` instance reads
    ops_.push_back(next);
    op = &ops_.back();
  }
  if (page >= 0) op->page = page;
  if (image) { op->image = image; op->slice_first = slice_first; op->slice_rows = slice_rows; }
  ++op->count;
  now_.covered_px += static_cast<std::uint64_t>(v[2]) * static_cast<std::uint64_t>(v[3]);
  if (depth_ == 0) damage_tracker_note(v[0], v[1], v[2], v[3]);
  Instance& i = instances_.emplace_back();
  i = {};
  set(i.quad, float(v[0]), float(v[1]), float(v[0] + v[2]), float(v[1] + v[3]));
  set(i.head, float(kind), 1.0f, 0.0f, 0.0f);
  return i;
}

void GpuCanvas::bury(const int v[4]) {
  // Small covers save less than the walk back costs.
  if (static_cast<long long>(v[2]) * v[3] < 250000) return;
  const float x0 = float(v[0]), y0 = float(v[1]), x1 = float(v[0] + v[2]), y1 = float(v[1] + v[3]);
  int nested = 0;
  for (std::size_t k = ops_.size(); k-- > 0;) {
    const Op& op = ops_[k];
    if (op.type == OpType::move) return; // it copies what was drawn before it
    if (op.type == OpType::end) ++nested;
    else if (op.type == OpType::begin && nested-- == 0) return;
    if (op.type != OpType::draw || nested) continue;
    for (int i = op.first; i < op.first + op.count; ++i) {
      float (&q)[4] = instances_[i].quad;
      if (q[2] <= q[0] || q[0] < x0 || q[1] < y0 || q[2] > x1 || q[3] > y1) continue;
      now_.covered_px -= static_cast<std::uint64_t>((q[2] - q[0]) * (q[3] - q[1]));
      q[2] = q[0]; q[3] = q[1];
    }
  }
}

std::uint32_t* GpuCanvas::stream(std::size_t count, int& page, int& offset) {
  if (count > static_cast<std::size_t>(page_texels_)) return nullptr;
  page = -1;
  for (int i = int(pages_.size()) - 1; i >= 0 && page < 0; --i)
    if (pages_[i].used && pages_[i].used + count <= static_cast<std::size_t>(page_texels_)) page = i;
  for (int i = 0; i < int(pages_.size()) && page < 0; ++i)
    if (!pages_[i].used) page = i;
  if (page < 0) { page = int(pages_.size()); pages_.emplace_back(); }
  Page& p = pages_[page];
  if (p.texels.size() < p.used + count) p.texels.resize(std::min<std::size_t>(page_texels_, std::max(p.used + count, p.texels.size() * 2)));
  offset = int(p.used);
  p.used += count;
  return p.texels.data() + offset;
}

void GpuCanvas::rows(const void* src, int stride, float alpha, int x, int y, int w, int h) {
  if (!src || w <= 0 || h <= 0 || w > page_texels_) return;
  const auto* from = static_cast<const std::uint8_t*>(src);
  now_.payload_px += static_cast<std::uint64_t>(w) * static_cast<std::uint64_t>(h);
  // The engine emits most of these a row at a time: rows under each other continue one draw.
  for (int done = 0; done < h;) {
    const int count = std::min(h - done, page_texels_ / w);
    int page = 0, offset = 0;
    std::uint32_t* to = stream(static_cast<std::size_t>(w) * count, page, offset);
    if (!to) return;
    for (int row = 0; row < count; ++row)
      std::memcpy(to + static_cast<std::size_t>(row) * w, from + static_cast<std::size_t>(done + row) * stride, static_cast<std::size_t>(w) * 4);
    if (!instances_.empty() && !ops_.empty() && ops_.back().type == OpType::draw && ops_.back().page == page) {
      Instance& last = instances_.back();
      if (int(last.head[0]) == pixels && last.head[1] == alpha && last.quad[0] == float(x) && last.quad[2] == float(x + w) &&
          last.quad[3] == float(y + done) && int(last.head[2]) + int(last.quad[3] - last.quad[1]) * w == offset) {
        last.quad[3] += float(count);
        now_.covered_px += static_cast<std::uint64_t>(w) * count;
        if (depth_ == 0) damage_tracker_note(x, y + done, w, count);
        done += count;
        continue;
      }
    }
    const int visible[4] = {x, y + done, w, count};
    Instance& i = push(pixels, visible, page);
    set(i.head, float(pixels), alpha, float(offset), 0);
    set(i.box, float(x), float(y + done), float(w), 0);
    done += count;
  }
}

bool GpuCanvas::draw_shape(std::uint32_t argb, const ERCanvasShape& s, const int visible[4]) {
  Instance& i = push(shape, visible);
  premultiplied(i.color, argb);
  outline(i.box, i.radii, s);
  return true;
}

bool GpuCanvas::draw_glyph(const std::uint8_t* bits, int bpp, int w, int h, int x, int y, std::uint32_t argb, const int visible[4]) {
  auto found = glyph_at_.find(bits);
  if (found == glyph_at_.end()) {
    const std::size_t need = static_cast<std::size_t>(w) * h;
    if (glyph_used_ + need > glyphs_.size()) return false; // drawn as spans; flush() makes room
    std::uint8_t* to = glyphs_.data() + glyph_used_;
    const int stride = bpp == 8 ? w : bpp == 4 ? (w + 1) / 2 : (w + 3) / 4;
    for (int row = 0; row < h; ++row)
      for (int col = 0; col < w; ++col) {
        const std::uint8_t* line = bits + static_cast<std::size_t>(row) * stride;
        *to++ = bpp == 8   ? line[col]
                : bpp == 4 ? static_cast<std::uint8_t>(((col & 1) ? line[col >> 1] & 15 : line[col >> 1] >> 4) * 17)
                           : static_cast<std::uint8_t>(((line[col >> 2] >> (6 - (col & 3) * 2)) & 3) * 85);
      }
    found = glyph_at_.emplace(bits, int(glyph_used_)).first;
    glyph_used_ += need;
  }
  Instance& i = push(glyph, visible);
  i.head[2] = float(found->second);
  premultiplied(i.color, argb);
  set(i.box, float(x), float(y), float(w), float(h));
  return true;
}

const GpuCanvas::Image* GpuCanvas::find_image(const ERCanvasImage& source) {
  const auto found = images_.find(source.name);
  if (found != images_.end() && found->second.width == source.image_w && found->second.height == source.image_h) {
    found->second.drawn = frame_;
    return &found->second;
  }
  if (found != images_.end()) return nullptr; // the name's pixels changed size within a frame: spans
  // A slice holds its rows and the next one's first, for the bilinear pair.
  Image image{source.image_w, source.image_h, page_texels_ / source.image_w - 1, {}, {}, frame_};
  if (image.rows < 1) return nullptr;
  const int slices = (source.image_h + image.rows - 1) / image.rows;
  image.buffers.resize(slices);
  image.textures.resize(slices);
  glGenBuffers(slices, image.buffers.data());
  glGenTextures(slices, image.textures.data());
  std::vector<std::uint32_t> wide;
  for (int i = 0; i < slices; ++i) {
    const int first = i * image.rows, count = std::min(image.rows + 1, source.image_h - first);
    const std::size_t start = static_cast<std::size_t>(first) * source.image_w, texels = static_cast<std::size_t>(count) * source.image_w;
    const void* data = static_cast<const std::uint32_t*>(source.pixels) + start;
    if (source.format == ER_IMG_RGB565) {
      const auto* p = static_cast<const std::uint16_t*>(source.pixels) + start;
      wide.resize(texels);
      for (std::size_t k = 0; k < texels; ++k) {
        const std::uint32_t r = p[k] >> 11, g = (p[k] >> 5) & 63, b = p[k] & 31;
        wide[k] = 0xFF000000u | (r << 3 | r >> 2) << 16 | (g << 2 | g >> 4) << 8 | (b << 3 | b >> 2);
      }
      data = wide.data();
    }
    glBindBuffer(GL_TEXTURE_BUFFER, image.buffers[i]);
    glBufferData(GL_TEXTURE_BUFFER, static_cast<GLsizeiptr>(texels * 4), data, GL_STATIC_DRAW);
    glBindTexture(GL_TEXTURE_BUFFER, image.textures[i]);
    glTexBuffer(GL_TEXTURE_BUFFER, GL_RGBA8, image.buffers[i]);
  }
  const std::size_t texels = static_cast<std::size_t>(source.image_w) * source.image_h;
  image_texels_ += texels;
  now_.image_px += texels;
  return &images_.emplace(source.name, std::move(image)).first->second;
}

void GpuCanvas::free_images() {
  if (image_texels_ <= kKeptImageTexels) return;
  std::vector<std::pair<std::uint64_t, const std::string*>> idle;
  for (const auto& [name, image] : images_)
    if (image.drawn != frame_) idle.push_back({image.drawn, &name});
  std::sort(idle.begin(), idle.end());
  for (const auto& [drawn, name] : idle) {
    if (image_texels_ <= kKeptImageTexels) break;
    const auto at = images_.find(*name);
    glDeleteTextures(int(at->second.textures.size()), at->second.textures.data());
    glDeleteBuffers(int(at->second.buffers.size()), at->second.buffers.data());
    image_texels_ -= static_cast<std::size_t>(at->second.width) * at->second.height;
    images_.erase(at);
  }
}

bool GpuCanvas::draw_image(const ERCanvasImage& source, const int visible[4]) {
  const Image* image = source.image_w > 0 && source.image_h > 0 ? find_image(source) : nullptr;
  if (!image) return false;
  if (source.opaque && !source.mask.w) bury(visible);
  const int slices = int(image->textures.size());
  for (int k = 0; k < slices; ++k) {
    // The destination rows whose upper sample row the slice holds, one of margin each way: the shader keeps
    // exactly its own. The first and last slices also take the rows clamped to the image's edges.
    const auto edge = [&](int row) {
      return source.dst_y + int((double(row - source.src_y) + 0.5) * source.dst_h / source.src_h);
    };
    const int top = k == 0 ? visible[1] : std::max(visible[1], edge(k * image->rows) - 1);
    const int bottom = k == slices - 1 ? visible[1] + visible[3] : std::min(visible[1] + visible[3], edge((k + 1) * image->rows) + 2);
    if (bottom <= top) continue;
    const int part[4] = {visible[0], top, visible[2], bottom - top};
    Instance& i = push(GpuCanvas::image, part, -1, image->textures[k], k * image->rows, image->rows);
    i.head[2] = float(source.image_w);
    if (source.tint) set(i.color, float((source.tint >> 16) & 0xFF) / 255.0f, float((source.tint >> 8) & 0xFF) / 255.0f,
                         float(source.tint & 0xFF) / 255.0f, 1.0f);
    outline(i.box, i.radii, source.mask);
    set(i.a, float(source.src_x), float(source.src_y), float(source.src_w), float(source.src_h));
    set(i.b, float(source.dst_x), float(source.dst_y), float(source.dst_w), float(source.dst_h));
  }
  return true;
}

bool GpuCanvas::draw_gradient(const ERCanvasGradient& g, const int visible[4]) {
  int page = 0, offset = 0;
  std::uint32_t* to = stream(static_cast<std::size_t>(g.count) * 2, page, offset);
  if (!to) return false;
  std::memcpy(to, g.ramp, static_cast<std::size_t>(g.count) * 8);
  Instance& i = push(gradient, visible, page);
  i.head[2] = float(offset);
  outline(i.box, i.radii, g.shape);
  set(i.a, g.c0, g.cx, g.cy, float(g.count));
  set(i.b, g.center_x, g.center_y, g.scale, g.radial ? 1.0f : 0.0f);
  return true;
}

bool GpuCanvas::begin_group(const int v[4]) {
  if (depth_ >= kMaxGroups || !target(depth_ + 1)) return false;
  ++depth_;
  Op op{};
  op.type = OpType::begin;
  std::copy(v, v + 4, op.rect);
  op.depth = depth_;
  ops_.push_back(op);
  group_rects_.insert(group_rects_.end(), v, v + 4);
  ++now_.groups;
  return true;
}

void GpuCanvas::end_group(std::uint8_t alpha) {
  int rect[4];
  std::copy(group_rects_.end() - 4, group_rects_.end(), rect);
  group_rects_.resize(group_rects_.size() - 4);
  --depth_;
  if (alpha == 0) { // nothing of it shows
    std::size_t begin = ops_.size();
    while (begin > 0 && !(ops_[begin - 1].type == OpType::begin && ops_[begin - 1].depth == depth_ + 1)) --begin;
    std::size_t kept = instances_.size();
    for (std::size_t i = begin; i < ops_.size(); ++i)
      if (ops_[i].type == OpType::draw) { kept = static_cast<std::size_t>(ops_[i].first); break; }
    ops_.resize(begin ? begin - 1 : 0);
    instances_.resize(kept);
    if (depth_ == 0) damage_tracker_note(rect[0], rect[1], rect[2], rect[3]);
    return;
  }
  Op op{};
  op.type = OpType::end;
  op.depth = depth_;
  ops_.push_back(op);
  push(group, rect).head[1] = float(alpha) / 255.0f;
}

bool GpuCanvas::flush() {
  ++frame_;
  last_ = now_;
  now_ = {};
  if (ops_.empty()) return true;
  last_.instances = std::uint32_t(instances_.size());
  for (Page& p : pages_) {
    if (!p.used) continue;
    if (!p.buffer) {
      glGenBuffers(1, &p.buffer);
      glGenTextures(1, &p.texture);
      glBindBuffer(GL_TEXTURE_BUFFER, p.buffer);
      glBufferData(GL_TEXTURE_BUFFER, static_cast<GLsizeiptr>(page_texels_) * 4, nullptr, GL_DYNAMIC_DRAW);
      glBindTexture(GL_TEXTURE_BUFFER, p.texture);
      glTexBuffer(GL_TEXTURE_BUFFER, GL_RGBA8, p.buffer);
    }
    glBindBuffer(GL_TEXTURE_BUFFER, p.buffer);
    glBufferSubData(GL_TEXTURE_BUFFER, 0, static_cast<GLsizeiptr>(p.used) * 4, p.texels.data());
    p.used = 0;
  }
  if (glyph_sent_ < glyph_used_) {
    const std::size_t from = glyph_sent_ & ~std::size_t{3};
    glBindBuffer(GL_TEXTURE_BUFFER, glyph_buffer_);
    glBufferSubData(GL_TEXTURE_BUFFER, static_cast<GLintptr>(from), static_cast<GLsizeiptr>(glyph_used_ - from), glyphs_.data() + from);
    glyph_sent_ = glyph_used_;
  }
  glBindBuffer(GL_TEXTURE_BUFFER, 0);
  glBindVertexArray(vao_);
  glBindBuffer(GL_ARRAY_BUFFER, vbo_);
  const std::size_t bytes = instances_.size() * sizeof(Instance);
  if (bytes > vbo_bytes_) {
    vbo_bytes_ = std::max(bytes, vbo_bytes_ * 2);
    glBufferData(GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(vbo_bytes_), nullptr, GL_DYNAMIC_DRAW);
  }
  if (bytes) glBufferSubData(GL_ARRAY_BUFFER, 0, static_cast<GLsizeiptr>(bytes), instances_.data());

  glUseProgram(program_);
  const auto uniform = [&](const char* name) { return glGetUniformLocation(program_, name); };
  glUniform2f(uniform("size"), float(width_), float(height_));
  glUniform1i(uniform("stream"), 0);
  glUniform1i(uniform("glyphs"), 1);
  glUniform1i(uniform("image"), 2);
  glUniform1i(uniform("group"), 3);
  const GLint slice = uniform("slice");
  glActiveTexture(GL_TEXTURE1);
  glBindTexture(GL_TEXTURE_BUFFER, glyph_texture_);
  glDisable(GL_DEPTH_TEST);
  glDisable(GL_SCISSOR_TEST);
  glDisable(GL_FRAMEBUFFER_SRGB);
  glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
  glViewport(0, 0, width_, height_);
  glBindFramebuffer(GL_FRAMEBUFFER, targets_[0].framebuffer);
  for (const Op& op : ops_) {
    if (op.type == OpType::draw) {
      if (op.blend) glEnable(GL_BLEND); else glDisable(GL_BLEND);
      // Every sampler keeps a texture of its own kind bound, read or not.
      glActiveTexture(GL_TEXTURE0);
      glBindTexture(GL_TEXTURE_BUFFER, op.page >= 0 ? pages_[op.page].texture : glyph_texture_);
      glActiveTexture(GL_TEXTURE2);
      glBindTexture(GL_TEXTURE_BUFFER, op.image ? op.image : glyph_texture_);
      glActiveTexture(GL_TEXTURE3);
      const bool composite = int(instances_[op.first].head[0]) == group;
      glBindTexture(GL_TEXTURE_2D, composite ? targets_[op.depth].texture : 0);
      glUniform2i(slice, op.slice_first, op.slice_rows);
      // No base-instance draw before GL 4.2: the attributes start at the draw's first instance.
      for (int i = 0; i < 7; ++i)
        glVertexAttribPointer(i, 4, GL_FLOAT, GL_FALSE, sizeof(Instance),
                              reinterpret_cast<const void*>(static_cast<std::uintptr_t>(op.first) * sizeof(Instance) + i * 4 * sizeof(float)));
      glDrawArraysInstanced(GL_TRIANGLE_STRIP, 0, 4, op.count);
      ++last_.draws;
    } else if (op.type == OpType::begin) {
      glActiveTexture(GL_TEXTURE3);
      glBindTexture(GL_TEXTURE_2D, 0);
      glBindFramebuffer(GL_FRAMEBUFFER, targets_[op.depth].framebuffer);
      glEnable(GL_SCISSOR_TEST);
      glScissor(op.rect[0], op.rect[1], op.rect[2], op.rect[3]);
      glClearColor(0, 0, 0, 0);
      glClear(GL_COLOR_BUFFER_BIT);
      glDisable(GL_SCISSOR_TEST);
    } else if (op.type == OpType::end) {
      glBindFramebuffer(GL_FRAMEBUFFER, targets_[op.depth].framebuffer);
    } else {
      if (!scratch_.texture) {
        // Built as one more target, then kept apart.
        if (!target(int(targets_.size()))) return false;
        scratch_ = targets_.back();
        targets_.pop_back();
      }
      const int x = op.rect[0], y = op.rect[1], w = op.rect[2], h = op.rect[3];
      const auto copy = [&](unsigned int from, unsigned int to, int fx, int fy, int tx, int ty) {
        glBindFramebuffer(GL_READ_FRAMEBUFFER, from);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, to);
        glBlitFramebuffer(fx, fy, fx + w, fy + h, tx, ty, tx + w, ty + h, GL_COLOR_BUFFER_BIT, GL_NEAREST);
      };
      copy(targets_[0].framebuffer, scratch_.framebuffer, x, y, x, y);
      copy(scratch_.framebuffer, targets_[0].framebuffer, x, y, op.dx, op.dy);
      glBindFramebuffer(GL_FRAMEBUFFER, targets_[0].framebuffer);
    }
  }
  glDisable(GL_BLEND);
  glActiveTexture(GL_TEXTURE0);
  glBindVertexArray(0);
  glBindFramebuffer(GL_FRAMEBUFFER, 0);
  ops_.clear();
  instances_.clear();
  free_images();
  if (glyph_used_ > glyphs_.size() / 8 * 7) { // start over: what is on screen comes back as it is drawn
    glyph_at_.clear();
    glyph_used_ = glyph_sent_ = 0;
  }
  return glGetError() == GL_NO_ERROR;
}

void GpuCanvas::time_begin() {
  constexpr std::uint64_t ring = std::extent_v<decltype(queries_)>;
  if (!queries_[0]) glGenQueries(int(ring), queries_);
  while (query_read_ < query_begun_) {
    const GLuint query = queries_[query_read_ % ring];
    GLuint ready = 0;
    glGetQueryObjectuiv(query, GL_QUERY_RESULT_AVAILABLE, &ready);
    if (!ready) break;
    GLuint64 ns = 0;
    glGetQueryObjectui64v(query, GL_QUERY_RESULT, &ns);
    gpu_us_ = static_cast<std::uint32_t>(ns / 1000);
    ++query_read_;
  }
  timing_ = query_begun_ - query_read_ < ring;
  if (timing_) glBeginQuery(GL_TIME_ELAPSED, queries_[query_begun_ % ring]);
}

void GpuCanvas::time_end() {
  if (!timing_) return;
  glEndQuery(GL_TIME_ELAPSED);
  timing_ = false;
  ++query_begun_;
}

const char* GpuCanvas::describe() {
  std::snprintf(line_, sizeof line_, "canvas: inst=%u draws=%u groups=%u moves=%u payload=%llukpx cover=%llukpx image=%llukpx gpu=%uus gl=%zuMiB",
                last_.instances, last_.draws, last_.groups, last_.moves, static_cast<unsigned long long>(last_.payload_px / 1000),
                static_cast<unsigned long long>(last_.covered_px / 1000), static_cast<unsigned long long>(last_.image_px / 1000), gpu_us_,
                gpu_bytes() >> 20);
  return line_;
}

std::size_t GpuCanvas::gpu_bytes() const {
  const std::size_t target = static_cast<std::size_t>(width_) * height_ * 4;
  std::size_t pages = 0;
  for (const Page& p : pages_) pages += p.buffer ? static_cast<std::size_t>(page_texels_) * 4 : 0;
  return target * (targets_.size() + (scratch_.texture ? 1 : 0)) + image_texels_ * 4 + pages + glyphs_.size() + vbo_bytes_;
}

void GpuCanvas::release() {
  if (scratch_.texture) targets_.push_back(scratch_);
  scratch_ = {};
  for (const Target& t : targets_) { glDeleteFramebuffers(1, &t.framebuffer); glDeleteTextures(1, &t.texture); }
  targets_.clear();
  for (const auto& [name, image] : images_) {
    glDeleteTextures(int(image.textures.size()), image.textures.data());
    glDeleteBuffers(int(image.buffers.size()), image.buffers.data());
  }
  images_.clear();
  for (const Page& p : pages_) if (p.buffer) { glDeleteTextures(1, &p.texture); glDeleteBuffers(1, &p.buffer); }
  pages_.clear();
  if (glyph_texture_) glDeleteTextures(1, &glyph_texture_);
  if (glyph_buffer_) glDeleteBuffers(1, &glyph_buffer_);
  if (queries_[0]) glDeleteQueries(int(std::size(queries_)), queries_);
  std::fill(std::begin(queries_), std::end(queries_), 0u);
  query_begun_ = query_read_ = 0;
  if (vbo_) glDeleteBuffers(1, &vbo_);
  if (vao_) glDeleteVertexArrays(1, &vao_);
  if (program_) glDeleteProgram(program_);
  glyph_texture_ = glyph_buffer_ = vbo_ = vao_ = program_ = texture_ = 0;
  ops_.clear(); instances_.clear(); glyph_at_.clear();
  image_texels_ = glyph_used_ = glyph_sent_ = vbo_bytes_ = 0;
}
