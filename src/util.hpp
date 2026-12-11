// SignalEye - Copyright (C) 2026 Vaibhav
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Shared small utilities: progress bar (required UX for anything long-running),
// letterbox resize, JPEG encode/decode, annotation drawing, MJPEG AVI writer.
#include <algorithm>
#include <climits>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>
#include <stb_image.h>
// Implementation lives in exactly one TU: src/stb_impl.cpp (do NOT define
// STB_IMAGE_IMPLEMENTATION / STB_IMAGE_WRITE_IMPLEMENTATION here).
#include <stb_image_write.h>
#include "types.hpp"

namespace signaleye::util {

// ---- progress bar: prints "label [####----] 42%\r" to stdout ----
inline void progress(const std::string& label, float frac) {
  frac = std::clamp(frac, 0.f, 1.f);
  int filled = (int)(frac * 40.f);
  std::string bar = label + " [";
  for (int i = 0; i < 40; i++) bar += (i < filled ? '#' : '-');
  char buf[32];
  snprintf(buf, sizeof(buf), "] %3d%%\r", (int)(frac * 100.f));
  bar += buf;
  std::cout << bar << std::flush;
}
inline void progress_done(const std::string& label) { progress(label, 1.f); std::cout << "\n"; }

// ---- JPEG helpers ----
// All helpers validate the frame invariant (w*h*3 <= rgb.size(), computed in
// uint64) before touching pixels - a truncated/empty buffer must never cause
// OOB reads inside stb or the letterbox loops (memory-audit slice 1).
inline bool frame_buffer_ok(const frame& f) {
  if (f.width <= 0 || f.height <= 0) return false;
  __uint128_t need = (__uint128_t)(uint32_t)f.width * (uint32_t)f.height * 3;
  return need <= f.rgb.size();
}
struct stb_pixels {
  unsigned char* p = nullptr;
  stb_pixels() = default;
  ~stb_pixels() { if (p) stbi_image_free(p); }
  stb_pixels(const stb_pixels&) = delete;
  stb_pixels& operator=(const stb_pixels&) = delete;
};
inline bool decode_jpeg_memory(const uint8_t* data, size_t len, frame& out) {
  if (!data || len == 0 || len > (size_t)INT_MAX) return false;
  int w = 0, h = 0;
  if (!stbi_info_from_memory(data, (int)len, &w, &h, nullptr)) return false;
  if (w <= 0 || h <= 0 || (__uint128_t)(uint32_t)w * (uint32_t)h > 32'000'000) return false;  // decompression-bomb cap
  stb_pixels px;
  px.p = stbi_load_from_memory(data, (int)len, &w, &h, nullptr, 3);
  if (!px.p) return false;
  frame tmp;
  tmp.width = w; tmp.height = h;
  tmp.rgb.assign(px.p, px.p + (size_t)w * (size_t)h * 3);  // bad_alloc: guard frees, out untouched
  out = std::move(tmp);                // commit only on success
  return true;
}
inline bool decode_image_file(const std::string& path, frame& out) {
  int w = 0, h = 0;
  if (!stbi_info(path.c_str(), &w, &h, nullptr)) return false;
  if (w <= 0 || h <= 0 || (__uint128_t)(uint32_t)w * (uint32_t)h > 32'000'000) return false;
  stb_pixels px;
  px.p = stbi_load(path.c_str(), &w, &h, nullptr, 3);
  if (!px.p) return false;
  frame tmp;
  tmp.width = w; tmp.height = h;
  tmp.rgb.assign(px.p, px.p + (size_t)w * (size_t)h * 3);
  out = std::move(tmp);
  return true;
}
inline std::vector<uint8_t> encode_jpeg(const frame& f, int quality = 80) {
  if (!frame_buffer_ok(f)) return {};
  struct ctx { std::vector<uint8_t>* out; bool failed = false; };
  auto cb = [](void* c, void* data, int size) {
    auto* v = (ctx*)c;
    if (!v || !v->out || !data || size < 0) { if (v) v->failed = true; return; }
    try {
      const uint8_t* p = (const uint8_t*)data;
      v->out->insert(v->out->end(), p, p + size);
    } catch (...) { v->failed = true; }  // never throw through stb's C frames
  };
  std::vector<uint8_t> out;
  ctx c{&out};
  int ok = stbi_write_jpg_to_func(cb, &c, f.width, f.height, 3, f.rgb.data(), quality);
  return (ok && !c.failed) ? out : std::vector<uint8_t>{};
}

// ---- letterbox resize (bilinear, RGB) ----
// Returns resized frame and the scale/padding used to map boxes back.
struct letterbox_info { float scale; int pad_x, pad_y, in_w, in_h; };
inline frame letterbox(const frame& src, int size, letterbox_info& info) {
  info = {0.f, 0, 0, src.width, src.height};
  if (!frame_buffer_ok(src) || size <= 0 || size > 16384) return frame{};  // audit slice1 H1/H2/H5
  info.in_w = src.width; info.in_h = src.height;
  info.scale = std::min((float)size / src.width, (float)size / src.height);
  int nw = std::max(1, (int)std::lround(src.width * info.scale));
  int nh = std::max(1, (int)std::lround(src.height * info.scale));
  info.pad_x = (size - nw) / 2; info.pad_y = (size - nh) / 2;
  frame dst; dst.width = size; dst.height = size;
  dst.rgb.assign((size_t)size * size * 3, 114);  // YOLO pad grey 114
  for (int y = 0; y < nh; y++) {
    float sy = (y + 0.5f) / info.scale - 0.5f;
    int y0 = std::clamp((int)std::floor(sy), 0, src.height - 1);
    int y1 = std::min(y0 + 1, src.height - 1);
    float wy = std::clamp(sy - y0, 0.f, 1.f);
    for (int x = 0; x < nw; x++) {
      float sx = (x + 0.5f) / info.scale - 0.5f;
      int x0 = std::clamp((int)std::floor(sx), 0, src.width - 1);
      int x1 = std::min(x0 + 1, src.width - 1);
      float wx = std::clamp(sx - x0, 0.f, 1.f);
      const uint8_t* p00 = &src.rgb[((size_t)y0 * src.width + x0) * 3];
      const uint8_t* p10 = &src.rgb[((size_t)y0 * src.width + x1) * 3];
      const uint8_t* p01 = &src.rgb[((size_t)y1 * src.width + x0) * 3];
      const uint8_t* p11 = &src.rgb[((size_t)y1 * src.width + x1) * 3];
      uint8_t* d = &dst.rgb[((size_t)(y + info.pad_y) * size + (x + info.pad_x)) * 3];
      for (int c = 0; c < 3; c++) {
        float v = (p00[c] * (1 - wx) + p10[c] * wx) * (1 - wy) + (p01[c] * (1 - wx) + p11[c] * wx) * wy;
        d[c] = (uint8_t)std::clamp(v, 0.f, 255.f);
      }
    }
  }
  return dst;
}

// Rectangular letterbox (target W x H may differ; for non-square ONNX inputs).
inline frame letterbox_rect(const frame& src, int tw, int th, letterbox_info& info) {
  info = {0.f, 0, 0, src.width, src.height};
  if (!frame_buffer_ok(src) || tw <= 0 || th <= 0 || tw > 16384 || th > 16384) return frame{};  // audit slice1
  info.in_w = src.width; info.in_h = src.height;
  info.scale = std::min((float)tw / src.width, (float)th / src.height);
  int nw = std::max(1, (int)std::lround(src.width * info.scale));
  int nh = std::max(1, (int)std::lround(src.height * info.scale));
  info.pad_x = (tw - nw) / 2; info.pad_y = (th - nh) / 2;
  frame dst; dst.width = tw; dst.height = th;
  dst.rgb.assign((size_t)tw * th * 3, 114);
  for (int y = 0; y < nh; y++) {
    float sy = (y + 0.5f) / info.scale - 0.5f;
    int y0 = std::clamp((int)std::floor(sy), 0, src.height - 1);
    int y1 = std::min(y0 + 1, src.height - 1);
    float wy = std::clamp(sy - y0, 0.f, 1.f);
    for (int x = 0; x < nw; x++) {
      float sx = (x + 0.5f) / info.scale - 0.5f;
      int x0 = std::clamp((int)std::floor(sx), 0, src.width - 1);
      int x1 = std::min(x0 + 1, src.width - 1);
      float wx = std::clamp(sx - x0, 0.f, 1.f);
      const uint8_t* p00 = &src.rgb[((size_t)y0 * src.width + x0) * 3];
      const uint8_t* p10 = &src.rgb[((size_t)y0 * src.width + x1) * 3];
      const uint8_t* p01 = &src.rgb[((size_t)y1 * src.width + x0) * 3];
      const uint8_t* p11 = &src.rgb[((size_t)y1 * src.width + x1) * 3];
      uint8_t* d = &dst.rgb[((size_t)(y + info.pad_y) * tw + (x + info.pad_x)) * 3];
      for (int c = 0; c < 3; c++) {
        float v = (p00[c] * (1 - wx) + p10[c] * wx) * (1 - wy) + (p01[c] * (1 - wx) + p11[c] * wx) * wy;
        d[c] = (uint8_t)std::clamp(v, 0.f, 255.f);
      }
    }
  }
  return dst;
}

// ---- safe URL parsing (never throws; one parser for the whole codebase) ----
struct http_url { std::string host; int port = 80; std::string path = "/"; bool tls = false; bool ok = false; };
inline http_url parse_http_url(const std::string& url_in) {
  http_url u;
  std::string url = url_in;
  // trim whitespace
  while (!url.empty() && (url.front() == ' ' || url.front() == '\t')) url.erase(url.begin());
  while (!url.empty() && (url.back() == ' ' || url.back() == '\t' || url.back() == '\r' || url.back() == '\n')) url.pop_back();
  if (url.empty()) return u;
  if (url.rfind("https://", 0) == 0) { u.tls = true; url = url.substr(8); u.port = 443; }
  else if (url.rfind("http://", 0) == 0) { url = url.substr(7); }
  // else: scheme-less "host[:port][/path]" treated as http (never amputate chars)
  auto slash = url.find('/');
  std::string hp = slash == std::string::npos ? url : url.substr(0, slash);
  u.path = slash == std::string::npos ? "/" : url.substr(slash);
  if (hp.find('@') != std::string::npos) return u;  // userinfo unsupported -> invalid, caller logs
  if (!hp.empty() && hp.front() == '[') {            // IPv6 literal [::1]:port
    auto close = hp.find(']');
    if (close == std::string::npos) return u;
    u.host = hp.substr(1, close - 1);
    if (close + 1 < hp.size()) {
      if (hp[close + 1] != ':') return u;
      std::string ps = hp.substr(close + 2);
      try { size_t used = 0; int p = std::stoi(ps, &used); if (used != ps.size() || p < 1 || p > 65535) return u; u.port = p; }
      catch (...) { return u; }
    }
  } else {
    auto colon = hp.rfind(':');
    if (colon != std::string::npos) {
      std::string ps = hp.substr(colon + 1);
      if (ps.empty()) return u;
      try { size_t used = 0; int p = std::stoi(ps, &used); if (used != ps.size() || p < 1 || p > 65535) return u; u.port = p; }
      catch (...) { return u; }
      u.host = hp.substr(0, colon);
    } else u.host = hp;
  }
  if (u.host.empty()) return u;
  for (char c : u.host) if (c == ' ' || c == '\t' || c == '"' || c == '\'') return u;
  u.ok = true;
  return u;
}

// ---- annotation drawing ----
inline void set_px(frame& f, int x, int y, uint8_t r, uint8_t g, uint8_t b) {
  if (x < 0 || y < 0 || x >= f.width || y >= f.height) return;
  size_t idx = ((size_t)y * (size_t)f.width + (size_t)x) * 3;
  if (idx + 3 > f.rgb.size()) return;  // audit slice2 M1: never trust w/h alone
  uint8_t* p = &f.rgb[idx];
  p[0] = r; p[1] = g; p[2] = b;
}
inline void draw_rect(frame& f, int x0, int y0, int x1, int y1, uint8_t r, uint8_t g, uint8_t b, int th = 2) {
  // Clamp in int64 first (audit slice2 L2: no signed overflow near INT extremes).
  auto cl = [&](int64_t v, int64_t hi) { return (int)std::clamp<int64_t>(v, 0, hi); };
  int cx0 = cl(x0, (int64_t)f.width - 1), cx1 = cl(x1, (int64_t)f.width - 1);
  int cy0 = cl(y0, (int64_t)f.height - 1), cy1 = cl(y1, (int64_t)f.height - 1);
  if (cx1 < cx0 || cy1 < cy0 || f.width <= 0 || f.height <= 0) return;
  int tmax = std::max(0, th);
  for (int t = 0; t < tmax; t++) {
    for (int x = cx0; x <= cx1; x++) { set_px(f, x, cy0 + t, r, g, b); set_px(f, x, cy1 - t, r, g, b); if (x == cx1) break; }
    for (int y = cy0; y <= cy1; y++) { set_px(f, cx0 + t, y, r, g, b); set_px(f, cx1 - t, y, r, g, b); if (y == cy1) break; }
  }
}
// Tiny 5x7-style font subset (A-Z 0-9 space - + : . / %) drawn as scalable blocks.
inline const char* glyph(char c) {
  // Every glyph is EXACTLY 15 chars (5 rows x 3 cols, no separators).
  // draw_text never reads past index 14 (audit C-5 regression guard).
  switch (c) {
    case '#': return "X XXXXX XXXXX X";
    case '%': return "X X  X X X  X X";
    case '+': return "    X XXX X    ";
    case '-': return "      XXX      ";
    case '.': return "             X ";
    case '/': return "  X  X X X  X  ";
    case '0': return " X X XX XX X X ";
    case '1': return " X XX  X  X XXX";
    case '2': return "XX   X X X  XXX";
    case '3': return "XX   X X   XXX ";
    case '4': return "X XX XXXX  X  X";
    case '5': return "XXXX  XX   XXX ";
    case '6': return " XXX  XX X X X ";
    case '7': return "XXX  X X X  X  ";
    case '8': return " X X X X X X X ";
    case '9': return " X X X XX  XXX ";
    case ':': return "    X     X    ";
    case 'A': return " X X XXXXX XX X";
    case 'B': return "XX X XXX X XXX ";
    case 'C': return " XXX  X  X   XX";
    case 'D': return "XX X XX XX XXX ";
    case 'E': return "XXXX  XX X  XXX";
    case 'F': return "XXXX  XX X  X  ";
    case 'G': return " XXX  X XX X XX";
    case 'H': return "X XX XXXXX XX X";
    case 'I': return "XXX X  X  X XXX";
    case 'J': return "  X  X  XX X X ";
    case 'K': return "X XX XXX X XX X";
    case 'L': return "X  X  X  X  XXX";
    case 'M': return "X XXXXX XX XX X";
    case 'N': return "X XXX X X  XX X";
    case 'O': return " X X XX XX X X ";
    case 'P': return "XX X XXX X  X  ";
    case 'Q': return " X X XX XXX   X";
    case 'R': return "XX X XXX X XX X";
    case 'S': return " XXX   X   XXX ";
    case 'T': return "XXX X  X  X  X ";
    case 'U': return "X XX XX XX X X ";
    case 'V': return "X XX XX X X  X ";
    case 'W': return "X XX XX XXXXX X";
    case 'X': return "X X X  X  X X X";
    case 'Y': return "X XX X X  X  X ";
    case 'Z': return "XXX  X X X  XXX";
    case '_': return "            XXX";
    default:  return "               ";
  }
}
inline void draw_text(frame& f, int x, int y, const std::string& text, uint8_t r, uint8_t g, uint8_t b, int scale = 2) {
  scale = std::clamp(scale, 1, 64);  // audit slice2 L3: bounded scale, int64 coords
  int64_t cx = x;
  for (char ch_raw : text) {
    if (cx > (int64_t)f.width) break;  // past the right edge: stop (also caps overflow runaway)
    char c = (ch_raw >= 'a' && ch_raw <= 'z') ? char(ch_raw - 'a' + 'A') : ch_raw;
    const char* gl = glyph(c);
    size_t glen = std::strlen(gl);
    for (int row = 0; row < 5; row++)
      for (int col = 0; col < 3; col++) {
        size_t idx = (size_t)(row * 3 + col);
        if (idx < glen && gl[idx] == 'X')
          for (int dy = 0; dy < scale; dy++)
            for (int dx = 0; dx < scale; dx++) {
              int64_t px = cx + (int64_t)col * scale + dx;
              int64_t py = (int64_t)y + (int64_t)row * scale + dy;
              if (px >= INT_MIN && px <= INT_MAX && py >= INT_MIN && py <= INT_MAX)
                set_px(f, (int)px, (int)py, r, g, b);
            }
      }
    cx += 4LL * scale;
  }
}

// ---- MJPEG AVI writer (no ffmpeg needed; plays in VLC / Windows Media Player) ----
// Builds the whole file in memory with exact field offsets, then writes it once.
inline bool write_avi_mjpg(const std::string& path, const std::vector<std::vector<uint8_t>>& jpgs,
                           int w, int h, int fps = 12) {
  if (jpgs.empty() || w <= 0 || h <= 0) return false;
  std::vector<uint8_t> b;
  auto tag = [&](const char* t) { b.insert(b.end(), t, t + 4); };
  auto u32 = [&](uint32_t v) { for (int i = 0; i < 4; i++) b.push_back((uint8_t)(v >> (8 * i))); };
  auto u16 = [&](uint16_t v) { b.push_back((uint8_t)v); b.push_back((uint8_t)(v >> 8)); };

  uint64_t movi64 = 0;
  for (auto& j : jpgs) movi64 += 8 + (uint64_t)j.size() + (uint64_t)(j.size() & 1);
  if (movi64 > 0xFFFFFF00ULL) return false;  // audit slice2 L4: never wrap uint32 RIFF fields
  uint32_t movi_bytes = (uint32_t)movi64;
  uint32_t strl_bytes = (8 + 56) + (8 + 40);                 // strh chunk + strf chunk
  uint32_t hdrl_bytes = (8 + 56) + (8 + 4 + 4 + strl_bytes); // avih chunk + LIST strl wrapper
  uint32_t idx_bytes = (uint32_t)jpgs.size() * 16;
  uint32_t riff_size = 4 + (8 + hdrl_bytes) + (8 + 4 + movi_bytes) + (8 + idx_bytes);

  tag("RIFF"); u32(riff_size); tag("AVI ");
  tag("LIST"); u32(hdrl_bytes); tag("hdrl");
  tag("avih"); u32(56);
  u32(1000000u / (uint32_t)std::max(1, fps));  // dwMicroSecPerFrame
  u32(0);                                      // dwMaxBytesPerSec
  u32(0);                                      // dwPaddingGranularity
  u32(0x10);                                   // dwFlags = AVIF_HASINDEX
  u32((uint32_t)jpgs.size());                  // dwTotalFrames
  u32(0);                                      // dwInitialFrames
  u32(1);                                      // dwStreams
  u32(0);                                      // dwSuggestedBufferSize
  u32((uint32_t)w);                            // dwWidth
  u32((uint32_t)h);                            // dwHeight
  u32(0); u32(0); u32(0); u32(0);              // dwReserved[4]
  tag("LIST"); u32(4 + strl_bytes); tag("strl");
  tag("strh"); u32(56);
  tag("vids"); tag("MJPG");
  u32(0);                                      // dwFlags
  u16(0); u16(0);                              // wPriority, wLanguage
  u32(0);                                      // dwInitialFrames
  u32(1);                                      // dwScale
  u32((uint32_t)std::max(1, fps));             // dwRate
  u32(0);                                      // dwStart
  u32((uint32_t)jpgs.size());                  // dwLength
  u32(0);                                      // dwSuggestedBufferSize
  u32(0xFFFFFFFFu);                            // dwQuality
  u32(0);                                      // dwSampleSize
  u16(0); u16(0); u16((uint16_t)w); u16((uint16_t)h);  // rcFrame
  tag("strf"); u32(40);
  u32(40); u32((uint32_t)w); u32((uint32_t)h); u16(1); u16(24);
  tag("MJPG"); u32((uint32_t)w * (uint32_t)h * 3); u32(0); u32(0); u32(0); u32(0);
  tag("LIST"); u32(4 + movi_bytes); tag("movi");
  std::vector<uint32_t> offsets;
  uint32_t off = 4;  // idx offsets relative to start of "movi" fourcc minus 4
  for (auto& j : jpgs) {
    offsets.push_back(off);
    tag("00dc"); u32((uint32_t)j.size());
    b.insert(b.end(), j.begin(), j.end());
    if (j.size() & 1) b.push_back(0);
    off += 8 + (uint32_t)j.size() + (uint32_t)(j.size() & 1);
  }
  tag("idx1"); u32(idx_bytes);
  for (size_t i = 0; i < jpgs.size(); i++) {
    tag("00dc"); u32(0x10);  // keyframe
    u32(offsets[i]); u32((uint32_t)jpgs[i].size());
  }
  std::ofstream out(path, std::ios::binary);
  if (!out) return false;
  out.write((const char*)b.data(), (std::streamsize)b.size());
  out.close();
  return !out.fail();  // audit: flush/close errors are failures, not successes
}

}  // namespace signaleye::util
