// SignalEye - Copyright (C) 2026 Vaibhav
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace signaleye {

// One RGB8 frame (row-major, no padding).
struct frame {
  int width = 0, height = 0;
  std::vector<uint8_t> rgb;  // width*height*3
  bool empty() const { return width <= 0 || height <= 0 || rgb.size() < (size_t)width * height * 3; }
};

// COCO class ids used: 0=person, 2=car, 3=motorcycle, 5=bus, 7=truck, 1=bicycle
struct detection {
  float x0 = 0, y0 = 0, x1 = 0, y1 = 0;  // pixels
  int class_id = 2;
  float confidence = 0.f;
  float cx() const { return (x0 + x1) * 0.5f; }
  float cy() const { return (y0 + y1) * 0.5f; }
  float w() const { return x1 - x0; }
  float h() const { return y1 - y0; }
};

inline const char* class_name(int id) {
  switch (id) {
    case 0: return "person";
    case 1: return "bicycle";
    case 2: return "car";
    case 3: return "motorcycle";
    case 5: return "bus";
    case 7: return "truck";
    default: return "vehicle";
  }
}
inline bool is_vehicle(int id) { return id == 1 || id == 2 || id == 3 || id == 5 || id == 7; }

struct track {
  int id = -1;
  detection det;
  float vx = 0, vy = 0;       // px/SECOND (smoothed)
  float speed = 0;            // px/second magnitude
  int age_frames = 0;         // frames since first seen
  int missed = 0;             // consecutive missed inferences
  int seen_count = 0;         // total inferences matched
  bool stopped = false;       // speed below stopped threshold recently
  float stop_duration_s = 0;  // continuous stopped time (updated by caller with dt)
  std::string approach;       // "NS_N","NS_S","EW_E","EW_W","" (set by zone logic)
};

}  // namespace signaleye
