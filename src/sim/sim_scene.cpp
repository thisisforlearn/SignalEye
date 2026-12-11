// SignalEye - Copyright (C) 2026 Vaibhav
// SPDX-License-Identifier: GPL-3.0-or-later
// Top-down synthetic intersection: toy roads, light-obeying traffic,
// pedestrians, and deterministic red-light / accident / queue scenarios.
// Pure C++20 / standard library only. No randomness at run time: every
// placement below is a fixed formula, so set_scenario() resets replayably.
#include "sim/sim_scene.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstddef>
#include <limits>
#include <utility>
#include <vector>

namespace signaleye {
namespace {

struct Color {
  uint8_t r, g, b;
};

Color shade(Color c, float f) {
  auto ch = [](uint8_t v, float k) {
    int n = static_cast<int>(std::lround(static_cast<float>(v) * k));
    return static_cast<uint8_t>(std::max(0, std::min(255, n)));
  };
  return Color{ch(c.r, f), ch(c.g, f), ch(c.b, f)};
}

void put_px(frame& img, int x, int y, Color c) {
  if (x < 0 || y < 0 || x >= img.width || y >= img.height) return;
  const std::size_t o = (static_cast<std::size_t>(y) * img.width + x) * 3;
  if (o + 2 >= img.rgb.size()) return;
  img.rgb[o] = c.r;
  img.rgb[o + 1] = c.g;
  img.rgb[o + 2] = c.b;
}

// Axis-aligned filled rectangle [x0,x1) x [y0,y1), clipped to the frame.
// Finite-checked + double-clamped before any float->int cast (audit slice17 M).
void fill_rect(frame& img, float x0, float y0, float x1, float y1, Color c) {
  if (!std::isfinite(x0) || !std::isfinite(y0) || !std::isfinite(x1) || !std::isfinite(y1)) return;
  if (x1 < x0) std::swap(x0, x1);
  if (y1 < y0) std::swap(y0, y1);
  const int ix0 = (int)std::clamp(std::floor((double)x0), 0.0, (double)img.width);
  const int iy0 = (int)std::clamp(std::floor((double)y0), 0.0, (double)img.height);
  const int ix1 = (int)std::clamp(std::ceil((double)x1), 0.0, (double)img.width);
  const int iy1 = (int)std::clamp(std::ceil((double)y1), 0.0, (double)img.height);
  for (int y = iy0; y < iy1; ++y)
    for (int x = ix0; x < ix1; ++x) put_px(img, x, y, c);
}

void disc(frame& img, float cx, float cy, float r, Color c) {
  if (!std::isfinite(cx) || !std::isfinite(cy) || !std::isfinite(r) || r < 0) return;
  // Pre-clip bbox to the frame (audit slice17 L2): bounded loops, no overflow.
  const int ix0 = (int)std::clamp(std::floor((double)cx - r), 0.0, (double)img.width);
  const int ix1 = (int)std::clamp(std::ceil((double)cx + r), 0.0, (double)img.width);
  const int iy0 = (int)std::clamp(std::floor((double)cy - r), 0.0, (double)img.height);
  const int iy1 = (int)std::clamp(std::ceil((double)cy + r), 0.0, (double)img.height);
  const float r2 = r * r;
  for (int y = iy0; y < iy1; ++y)
    for (int x = ix0; x < ix1; ++x) {
      const float dx = x + 0.5f - cx, dy = y + 0.5f - cy;
      if (dx * dx + dy * dy <= r2) put_px(img, x, y, c);
    }
}

void fill_polygon(frame& img, const std::vector<std::pair<float, float>>& pts, Color c) {
  if (pts.size() < 3) return;
  for (const auto& p : pts) if (!std::isfinite(p.first) || !std::isfinite(p.second)) return;
  float x0 = pts[0].first, x1 = pts[0].first, y0 = pts[0].second, y1 = pts[0].second;
  for (const auto& p : pts) {
    x0 = std::min(x0, p.first); x1 = std::max(x1, p.first);
    y0 = std::min(y0, p.second); y1 = std::max(y1, p.second);
  }
  const int ix0 = (int)std::clamp(std::floor((double)x0), 0.0, (double)img.width);
  const int ix1 = (int)std::clamp(std::ceil((double)x1), 0.0, (double)img.width);
  const int iy0 = (int)std::clamp(std::floor((double)y0), 0.0, (double)img.height);
  const int iy1 = (int)std::clamp(std::ceil((double)y1), 0.0, (double)img.height);
  const std::size_t n = pts.size();
  for (int y = iy0; y < iy1; ++y) {
    for (int x = ix0; x < ix1; ++x) {
      const float px = x + 0.5f, py = y + 0.5f;
      bool inside = false;
      for (std::size_t i = 0, j = n - 1; i < n; j = i++) {
        const float xi = pts[i].first, yi = pts[i].second;
        const float xj = pts[j].first, yj = pts[j].second;
        if ((yi > py) != (yj > py) &&
            px < (xj - xi) * (py - yi) / (yj - yi) + xi) inside = !inside;
      }
      if (inside) put_px(img, x, y, c);
    }
  }
}

char light_code(const std::string& s) {
  if (s.empty()) return 'R';
  const char c = static_cast<char>(std::toupper(static_cast<unsigned char>(s[0])));
  return (c == 'G' || c == 'Y' || c == 'R') ? c : 'R';
}

// Lane ids. Right-hand traffic: southbound on the east half of the vertical
// road, northbound on the west half; eastbound on the south half of the
// horizontal road, westbound on the north half.
enum lane_id { LANE_SB = 0, LANE_NB = 1, LANE_EB = 2, LANE_WB = 3 };

Color car_palette(int idx) {
  static const Color kPalette[] = {
      {198, 44, 38},  {44, 92, 190},  {232, 232, 235}, {38, 38, 44},
      {245, 180, 36}, {52, 160, 84},  {232, 110, 40},  {120, 80, 190},
      {95, 170, 200}, {170, 40, 110},
  };
  const int n = static_cast<int>(sizeof(kPalette) / sizeof(kPalette[0]));
  int i = idx % n;
  if (i < 0) i += n;
  return kPalette[i];
}

}  // namespace

struct sim_scene::impl {
  struct Car {
    int lane = LANE_SB;
    float pos = 0.f;        // centre along lane, increasing in travel direction
    float speed = 0.f;      // px/s along lane
    float cruise = 60.f;    // px/s
    float length = 48.f;    // along travel direction
    float width = 22.f;     // across (including wheels)
    int class_id = 2;       // 2 = car, 5 = bus
    Color color{198, 44, 38};
    bool committed = false;  // front has passed this pass's stop line
    bool waiting = false;    // held offscreen, waiting for a clear entry
    bool wrecked = false;    // stopped permanently (accident)
    bool designated_red = false;
    bool accident_car = false;
    int respawns = 0;
  };

  struct Ped {
    float x = 0.f, y = 0.f;
    int dir = 1;
    float speed = 30.f;
    float wait = 0.f;  // pause at a curb, seconds remaining
    float min_x = 0.f, max_x = 0.f;
    Color shirt{220, 60, 60};
  };

  int W = 640, H = 480;
  float scale = 1.f;  // px scale relative to the canonical 640x480 frame
  float vx0 = 0.f, vx1 = 0.f, hy0 = 0.f, hy1 = 0.f;  // road edges / intersection box
  scenario scen = scenario::normal;
  std::vector<Car> cars;
  std::vector<Ped> peds;
  float time_s = 0.f;
  bool accident_active = false;
  bool accident_done = false;
  int acc_a = -1, acc_b = -1;  // indexes of the two accident cars (SB, EB)

  impl(int width, int height, scenario initial) {
    W = std::clamp(width > 0 ? width : 640, 160, 4096);   // audit slice17 L: bounded allocation
    H = std::clamp(height > 0 ? height : 480, 120, 4096);
    scale = std::min(static_cast<float>(W) / 640.f, static_cast<float>(H) / 480.f);
    if (scale <= 0.f) scale = 1.f;
    vx0 = 0.45f * W; vx1 = 0.55f * W;
    hy0 = 0.45f * H; hy1 = 0.55f * H;
    apply_scenario(initial);
  }

  // ---- lane geometry -----------------------------------------------------
  static bool vertical(int lane) { return lane == LANE_SB || lane == LANE_NB; }

  float lane_x(int lane) const {  // fixed x of a vertical lane
    const float mid = 0.5f * (vx0 + vx1);
    return (lane == LANE_SB) ? 0.5f * (mid + vx1) : 0.5f * (vx0 + mid);
  }
  float lane_y(int lane) const {  // fixed y of a horizontal lane
    const float mid = 0.5f * (hy0 + hy1);
    return (lane == LANE_EB) ? 0.5f * (mid + hy1) : 0.5f * (hy0 + mid);
  }
  // pos ranges: cars spawn at pos_min (offscreen) and leave at pos_max.
  float pos_min(int lane) const {
    const float b = 85.f * scale;
    switch (lane) {
      case LANE_SB: return -b;
      case LANE_NB: return -static_cast<float>(H) - b;
      case LANE_EB: return -b;
      default: return -static_cast<float>(W) - b;  // WB
    }
  }
  float pos_max(int lane) const {
    const float b = 85.f * scale;
    switch (lane) {
      case LANE_SB: return static_cast<float>(H) + b;
      case LANE_EB: return static_cast<float>(W) + b;
      case LANE_NB: return b;
      default: return b;  // WB
    }
  }
  // Front-bumper pos at which a car must stop: the stop line sits just before
  // its crosswalk, 32*scale px ahead of the intersection edge.
  float stop_front_pos(int lane) const {
    const float off = 32.f * scale;
    switch (lane) {
      case LANE_SB: return hy0 - off;
      case LANE_NB: return -(hy1 + off);
      case LANE_EB: return vx0 - off;
      default: return -(vx1 + off);  // WB
    }
  }
  float stop_centre_pos(int lane, float len) const {
    return stop_front_pos(lane) - 0.5f * len;
  }
  static float front_pos(const Car& c) { return c.pos + 0.5f * c.length; }

  std::pair<float, float> centre(const Car& c) const {
    switch (c.lane) {
      case LANE_SB: return {lane_x(c.lane), c.pos};
      case LANE_NB: return {lane_x(c.lane), -c.pos};
      case LANE_EB: return {c.pos, lane_y(c.lane)};
      default: return {-c.pos, lane_y(c.lane)};  // WB
    }
  }

  // ---- fleet construction ------------------------------------------------
  int add_car(int lane, float pos, float cruise, float len, float wid, int cls,
              int color_idx, float speed_init) {
    Car c;
    c.lane = lane;
    c.pos = pos;
    c.cruise = cruise;
    c.length = len;
    c.width = wid;
    c.class_id = cls;
    c.color = (cls == 5) ? Color{205, 212, 218} : car_palette(color_idx);
    c.speed = speed_init;
    c.committed = front_pos(c) > stop_front_pos(lane) + 0.75f * scale;
    cars.push_back(c);
    return static_cast<int>(cars.size()) - 1;
  }

  // Car placed by fraction of its lane path (0 = entry edge, 1 = exit edge).
  int add_car_at_fraction(int lane, float frac, float cruise, float len, float wid,
                          int cls, int color_idx) {
    const float p = pos_min(lane) + frac * (pos_max(lane) - pos_min(lane));
    return add_car(lane, p, cruise, len, wid, cls, color_idx, cruise * 0.9f);
  }

  void reset_peds() {
    peds.clear();
    const float y1 = hy1 + 4.f * scale;    // south crosswalk band (audit M7/L5:
    const float y2 = hy1 + 24.f * scale;   // lanes 20px apart > 17px GT box height)
    Ped a;
    a.x = vx0 + 8.f * scale; a.y = y1; a.dir = 1; a.speed = 34.f * scale;
    a.min_x = vx0 - 30.f * scale; a.max_x = vx1 + 30.f * scale;
    a.shirt = Color{220, 60, 60};
    Ped b;
    b.x = vx1 - 12.f * scale; b.y = y2; b.dir = -1; b.speed = 27.f * scale;
    b.min_x = vx0 - 30.f * scale; b.max_x = vx1 + 30.f * scale;
    b.shirt = Color{60, 110, 220};
    peds.push_back(a);
    peds.push_back(b);
  }

  void apply_scenario(scenario s) {
    scen = s;
    time_s = 0.f;
    cars.clear();
    accident_active = false;
    accident_done = false;
    acc_a = acc_b = -1;
    const float u = scale;  // shorthand
    const float car_len = 48.f * u, car_wid = 22.f * u;
    const float bus_len = 74.f * u, bus_wid = 27.f * u;

    if (s == scenario::queue) {
      // Three cars queued per approach, leader held just before its stop
      // line, followers stacked behind at a 6px gap.
      const float gap = 6.f * u;
      const float lead_off = 18.f * u;
      int color = 0;
      const int lanes[4] = {LANE_SB, LANE_NB, LANE_EB, LANE_WB};
      const float lens[3] = {48.f * u, 52.f * u, 46.f * u};
      const float cruises[3] = {64.f * u, 58.f * u, 68.f * u};
      for (int li = 0; li < 4; ++li) {
        const int lane = lanes[li];
        float front = stop_front_pos(lane) - lead_off;
        for (int i = 0; i < 3; ++i) {
          const bool is_bus = (lane == LANE_WB && i == 1);
          const float len = is_bus ? bus_len : lens[i];
          const float wid = is_bus ? bus_wid : car_wid;
          const float pos = front - 0.5f * len;
          add_car(lane, pos, cruises[i], len, wid, is_bus ? 5 : 2, color++, 0.f);
          front = pos - 0.5f * len - gap;
        }
      }
    } else if (s == scenario::redlight) {
      // Normal scatter, except a red EB runner placed approaching its stop
      // line as the leader of its lane (a follower stacks behind it).
      add_car_at_fraction(LANE_SB, 0.22f, 72.f * u, 50.f * u, car_wid, 2, 1);
      add_car_at_fraction(LANE_SB, 0.80f, 64.f * u, 46.f * u, car_wid, 2, 4);
      add_car_at_fraction(LANE_NB, 0.20f, 68.f * u, 48.f * u, car_wid, 2, 5);
      add_car_at_fraction(LANE_NB, 0.72f, 50.f * u, bus_len, bus_wid, 5, 6);
      const int runner = add_car(
          LANE_EB, stop_centre_pos(LANE_EB, 50.f * u) - 85.f * u, 70.f * u,
          50.f * u, car_wid, 2, 0, 70.f * u);
      cars[runner].designated_red = true;
      const float fol_len = 46.f * u;
      const float fol_front = front_pos(cars[runner]) - cars[runner].length * 0.5f -
                              48.f * u - fol_len;
      add_car(LANE_EB, fol_front + 0.5f * fol_len, 62.f * u, fol_len, car_wid, 2, 7,
              56.f * u);
      add_car_at_fraction(LANE_WB, 0.32f, 66.f * u, 50.f * u, car_wid, 2, 8);
    } else if (s == scenario::accident) {
      // SB and EB cars timed to reach their lane crossing (the SE quadrant
      // of the intersection) together after ~2.7 s at cruise: start them the
      // same cruise-distance short of the crossing point, already rolling.
      accident_active = true;
      const float cruise = 68.f * u;
      const float dist = cruise * 2.7f;
      const float sb_len = 52.f * u, eb_len = 48.f * u;
      acc_a = add_car(LANE_SB, lane_y(LANE_EB) - dist, cruise, sb_len, car_wid, 2, 6,
                      cruise);
      cars[acc_a].accident_car = true;
      acc_b = add_car(LANE_EB, lane_x(LANE_SB) - dist, cruise, eb_len, car_wid, 2, 1,
                      cruise);
      cars[acc_b].accident_car = true;
      // Followers stacked behind each accident car.
      const float fol_gap = 34.f * u;
      const float sb_fol_len = 46.f * u;
      add_car(LANE_SB,
              cars[acc_a].pos - 0.5f * sb_len - fol_gap - 0.5f * sb_fol_len,
              60.f * u, sb_fol_len, car_wid, 2, 4, 60.f * u);
      const float eb_fol_len = 48.f * u;
      add_car(LANE_EB,
              cars[acc_b].pos - 0.5f * eb_len - fol_gap - 0.5f * eb_fol_len,
              62.f * u, eb_fol_len, car_wid, 2, 5, 62.f * u);
      // One car on each remaining approach (will queue behind the wreck via
      // the crossing-obstacle rule once it stops), one already past the
      // intersection on each of those lanes.
      const float nb_len = 48.f * u;
      add_car(LANE_NB, stop_centre_pos(LANE_NB, nb_len) - 135.f * u, 58.f * u, nb_len,
              car_wid, 2, 8, 58.f * u);
      add_car_at_fraction(LANE_NB, 0.72f, 54.f * u, car_len, car_wid, 2, 2);
      const float wb_len = 50.f * u;
      add_car(LANE_WB, stop_centre_pos(LANE_WB, wb_len) - 160.f * u, 60.f * u, wb_len,
              car_wid, 2, 9, 60.f * u);
      add_car_at_fraction(LANE_WB, 0.78f, 56.f * u, car_len, car_wid, 2, 3);
    } else {  // normal: 7 vehicles scattered, one of them a bus
      add_car_at_fraction(LANE_SB, 0.20f, 72.f * u, 50.f * u, car_wid, 2, 0);
      add_car_at_fraction(LANE_SB, 0.78f, 64.f * u, 46.f * u, car_wid, 2, 4);
      add_car_at_fraction(LANE_NB, 0.18f, 68.f * u, 48.f * u, car_wid, 2, 5);
      add_car_at_fraction(LANE_NB, 0.72f, 50.f * u, bus_len, bus_wid, 5, 6);
      add_car_at_fraction(LANE_EB, 0.16f, 70.f * u, 52.f * u, car_wid, 2, 1);
      add_car_at_fraction(LANE_EB, 0.76f, 62.f * u, 46.f * u, car_wid, 2, 7);
      add_car_at_fraction(LANE_WB, 0.30f, 66.f * u, 50.f * u, car_wid, 2, 8);
    }
    reset_peds();
  }

  // ---- respawn -----------------------------------------------------------
  bool entry_clear(const Car& self) const {
    const float need = 28.f * scale;
    const float p0 = pos_min(self.lane);
    for (const Car& o : cars) {
      if (&o == &self || o.waiting || o.lane != self.lane) continue;
      if (o.pos < p0 + 0.5f * o.length + 0.5f * self.length + need) return false;
    }
    return true;
  }

  void respawn_car(Car& c) {
    c.pos = pos_min(c.lane);
    c.speed = c.cruise * 0.75f;
    c.waiting = false;
    c.committed = false;
    // One-shot scenario roles do NOT repeat on respawn (audit M9): the
    // red-light runner runs the red exactly once per scenario arming.
    c.designated_red = false;
    c.accident_car = false;
    c.committed = front_pos(c) > stop_front_pos(c.lane) + 0.75f * scale;
    ++c.respawns;
  }

  // Stop limit (centre pos) imposed on `car` by a stopped wreck on a crossing
  // lane whose box overlaps this car's corridor and lies ahead of it.
  bool obstacle_limit(const Car& car, const Car& wreck, float& limit_out) const {
    if (&car == &wreck || car.lane == wreck.lane) return false;
    const auto cc = centre(car);
    const auto wc = centre(wreck);
    const float wre_w = vertical(wreck.lane) ? wreck.width : wreck.length;
    const float wre_h = vertical(wreck.lane) ? wreck.length : wreck.width;
    if (vertical(car.lane)) {
      if (!(cc.first - 0.5f * car.width < wc.first + 0.5f * wre_w &&
            wc.first - 0.5f * wre_w < cc.first + 0.5f * car.width)) return false;
    } else {
      if (!(cc.second - 0.5f * car.width < wc.second + 0.5f * wre_h &&
            wc.second - 0.5f * wre_h < cc.second + 0.5f * car.width)) return false;
    }
    const float gap = 6.f * scale;
    float limit = 0.f, proj_wreck = 0.f;
    switch (car.lane) {
      case LANE_SB:
        limit = (wc.second - 0.5f * wre_h) - gap - 0.5f * car.length;
        proj_wreck = wc.second; break;
      case LANE_NB:
        limit = -((wc.second + 0.5f * wre_h) + gap + 0.5f * car.length);
        proj_wreck = -wc.second; break;
      case LANE_EB:
        limit = (wc.first - 0.5f * wre_w) - gap - 0.5f * car.length;
        proj_wreck = wc.first; break;
      default:  // WB
        limit = -((wc.first + 0.5f * wre_w) + gap + 0.5f * car.length);
        proj_wreck = -wc.first; break;
    }
    if (proj_wreck <= car.pos) return false;                 // wreck not ahead
    if (limit < car.pos - 0.5f * scale) return false;        // front already past it
    limit_out = limit;
    return true;
  }

  // ---- swept segment-segment distance (audit M8: no tunneling at large dt) ----
  static float pt_seg_dist(float px, float py, float ax, float ay, float bx, float by) {
    const float dx = bx - ax, dy = by - ay;
    const float len2 = dx * dx + dy * dy;
    float t = 0.f;
    if (len2 > 0.f) t = std::clamp(((px - ax) * dx + (py - ay) * dy) / len2, 0.f, 1.f);
    const float cx = ax + t * dx - px, cy = ay + t * dy - py;
    return std::sqrt(cx * cx + cy * cy);
  }
  // (seg-seg helpers removed: accident check uses pt_seg_dist on the
  // relative-motion segment only - audit NEW-6.)

  // ---- simulation step ---------------------------------------------------
  sim_frame step_frame(float dt_s, const std::string& ns_light,
                       const std::string& ew_light) {
    const float dt = std::isfinite(dt_s) ? std::clamp(dt_s, 0.f, 1.f) : 0.f;  // audit slice16 L: NaN/inf dt must never poison positions (sort UB)
    time_s += dt;
    const char ns = light_code(ns_light);
    const char ew = light_code(ew_light);

    // Re-enter any held cars whose entry has cleared (before sorting, so
    // lane order is built from current positions).
    for (Car& c : cars) {
      if (c.waiting && entry_clear(c)) respawn_car(c);
    }

    // Snapshot centres BEFORE movement for the swept accident test (audit M8).
    std::vector<std::pair<float, float>> prev_centres;
    prev_centres.reserve(cars.size());
    for (const Car& c : cars) prev_centres.push_back(centre(c));

    // Defensive repair: non-finite state must never reach std::sort (audit slice16).
    for (Car& c : cars) {
      if (!std::isfinite(c.pos)) c.pos = 0.f;
      if (!std::isfinite(c.speed)) c.speed = 0.f;
    }
    const float accel = 85.f * scale;
    const float brake = 140.f * scale;
    const float profile = 60.f * scale;  // v_allow = sqrt(2*profile*d)
    const float gap = 6.f * scale;

    const int lane_order[4] = {LANE_SB, LANE_NB, LANE_EB, LANE_WB};
    for (int li = 0; li < 4; ++li) {
      const int lane = lane_order[li];
      std::vector<Car*> lane_cars;
      for (Car& c : cars)
        if (c.lane == lane && !c.waiting) lane_cars.push_back(&c);
      std::sort(lane_cars.begin(), lane_cars.end(),
                [](const Car* a, const Car* b) { return a->pos > b->pos; });

      const char light = vertical(lane) ? ns : ew;
      Car* leader = nullptr;
      for (Car* cp : lane_cars) {
        Car& car = *cp;
        if (car.wrecked) {
          car.speed = 0.f;
          leader = cp;
          continue;
        }

        // Yellow: only a fast car that is already very close may proceed;
        // a slow or stopped car treats yellow like red.
        if (!car.committed && light == 'Y' && car.speed > 18.f * scale) {
          const float dist_front = stop_front_pos(lane) - front_pos(car);
          if (dist_front <= std::max(16.f * scale, car.speed * 0.35f))
            car.committed = true;
        }
        bool must_stop = false;
        if (!car.designated_red && !car.committed &&
            !(car.accident_car && accident_active && !accident_done)) {
          if (light == 'R' || light == 'Y') must_stop = true;
        }

        float v_des = car.cruise;
        float stop_limit = 0.f, obs_limit = 0.f;
        bool has_stop = false, has_obs = false;
        if (must_stop) {
          stop_limit = stop_centre_pos(lane, car.length);
          has_stop = true;
          const float d = std::max(0.f, stop_limit - car.pos);
          v_des = std::min(v_des, std::sqrt(2.f * profile * d));
        }
        float lead_limit = 0.f;
        bool has_lead = false;
        if (leader != nullptr) {
          lead_limit = leader->pos - 0.5f * leader->length - 0.5f * car.length - gap;
          has_lead = true;
          const float d = std::max(0.f, lead_limit - car.pos);
          v_des = std::min(v_des, leader->speed + std::sqrt(2.f * profile * d));
        }
        for (const Car& w : cars) {
          if (!w.wrecked) continue;
          float lim = 0.f;
          if (obstacle_limit(car, w, lim)) {
            if (!has_obs || lim < obs_limit) obs_limit = lim;
            has_obs = true;
          }
        }
        if (has_obs) {
          const float d = std::max(0.f, obs_limit - car.pos);
          v_des = std::min(v_des, std::sqrt(2.f * profile * d));
        }

        if (car.speed < v_des) car.speed = std::min(v_des, car.speed + accel * dt);
        else car.speed = std::max(v_des, car.speed - brake * dt);
        car.pos += car.speed * dt;

        // Hard clamps: none of these can be overshot, whatever dt was.
        if (has_stop && !car.committed && car.pos > stop_limit) {
          car.pos = stop_limit;
          car.speed = 0.f;
        }
        if (has_lead && car.pos > lead_limit) {
          car.pos = lead_limit;
          car.speed = std::min(car.speed, leader->speed);
        }
        if (has_obs && car.pos > obs_limit) {
          car.pos = obs_limit;
          car.speed = 0.f;
        }
        if (!car.committed &&
            front_pos(car) > stop_front_pos(lane) + 0.75f * scale)
          car.committed = true;

        bool exited = false;
        if (car.pos > pos_max(lane)) {
          exited = true;
          if (entry_clear(car)) {
            respawn_car(car);
          } else {
            car.waiting = true;
            car.speed = 0.f;
          }
        }
        // An exited (respawned/held) car is no longer ahead of its followers.
        leader = exited ? nullptr : cp;
      }
    }

    // Accident pair: collide when their centres come within the sum of the
    // half-lengths, nudge a few px further in so the boxes visibly overlap,
    // then stop both permanently where they met.
    if (accident_active && !accident_done && acc_a >= 0 && acc_b >= 0 &&
        acc_a < static_cast<int>(cars.size()) && acc_b < static_cast<int>(cars.size())) {
      Car& a = cars[acc_a];
      Car& b = cars[acc_b];
      if (!a.waiting && !b.waiting) {
        const auto ca = centre(a);
        const auto cb = centre(b);
        const float thresh = 0.375f * (a.length + b.length);  // ~box overlap scale (audit M6)
        // Swept RELATIVE-motion test: origin distance to the (A-B) segment
        // over this step. Simultaneity-correct, no tunneling at large dt.
        float dist;
        if (acc_a < (int)prev_centres.size() && acc_b < (int)prev_centres.size()) {
          const auto pa = prev_centres[acc_a], pb = prev_centres[acc_b];
          dist = pt_seg_dist(0.f, 0.f, pa.first - pb.first, pa.second - pb.second,
                             ca.first - cb.first, ca.second - cb.second);
        } else {
          const float dx = ca.first - cb.first, dy = ca.second - cb.second;
          dist = std::sqrt(dx * dx + dy * dy);
        }
        if (dist < thresh) {
          const float boost = 5.f * scale;
          a.pos += boost;
          b.pos += boost;
          a.speed = b.speed = 0.f;
          a.wrecked = b.wrecked = true;
          accident_done = true;
        }
      }
    }

    // Pedestrians pace the south crosswalk, pausing briefly at each curb.
    // Audit M7: hold at the curb while a vertical-road car is bearing down on
    // the crosswalk (already-on-road peds keep walking to clear it).
    {
      const float cross_y = hy1 + 18.f * scale;
      bool traffic_near = false;
      for (const Car& c : cars) {
        if (c.waiting || c.wrecked) continue;
        const float cy = centre(c).second;
        // SB pos increases southward (centre.y == pos); NB centre.y == -pos.
        // Test both in y-space so NB actually triggers (audit H4).
        if (c.lane == LANE_SB && cy < cross_y && cy > cross_y - 110.f * scale && c.speed > 5.f * scale) traffic_near = true;
        if (c.lane == LANE_NB && cy > cross_y && cy < cross_y + 110.f * scale && c.speed > 5.f * scale) traffic_near = true;
      }
      for (Ped& p : peds) {
        if (p.wait > 0.f) {
          p.wait = std::max(0.f, p.wait - dt);
          continue;
        }
        const bool on_road = p.x > vx0 - 6.f * scale && p.x < vx1 + 6.f * scale;
        if (traffic_near && !on_road) continue;  // hold at curb
        p.x += static_cast<float>(p.dir) * p.speed * dt;
        if (p.x >= p.max_x) { p.x = p.max_x; p.dir = -1; p.wait = 1.2f; }
        else if (p.x <= p.min_x) { p.x = p.min_x; p.dir = 1; p.wait = 1.2f; }
      }
    }

    return render();
  }

  // ---- rendering ---------------------------------------------------------
  void draw_arrow(frame& img, float cx, float cy, int lane) const {
    // Shaft-and-head arrowhead in (along, across) lane coordinates.
    float ax = 0.f, ay = 1.f;  // travel direction
    switch (lane) {
      case LANE_SB: ax = 0.f; ay = 1.f; break;
      case LANE_NB: ax = 0.f; ay = -1.f; break;
      case LANE_EB: ax = 1.f; ay = 0.f; break;
      default: ax = -1.f; ay = 0.f; break;
    }
    const float px = -ay, py = ax;  // across
    const float s = scale;
    const std::pair<float, float> uv[] = {
        {-16.f * s, -3.5f * s}, {1.f * s, -3.5f * s}, {1.f * s, -9.f * s},
        {16.f * s, 0.f},        {1.f * s, 9.f * s},   {1.f * s, 3.5f * s},
        {-16.f * s, 3.5f * s}};
    std::vector<std::pair<float, float>> pts;
    for (const auto& q : uv)
      pts.emplace_back(cx + ax * q.first + px * q.second,
                       cy + ay * q.first + py * q.second);
    fill_polygon(img, pts, Color{232, 232, 228});
  }

  void draw_static(frame& img) const {
    const float s = scale;
    // Background: dark green-grey ground with slightly varied patches.
    fill_rect(img, 0, 0, W, H, Color{54, 64, 52});
    const Color patch{62, 72, 58};
    const float fx[] = {0.03f, 0.24f, 0.60f, 0.80f, 0.12f, 0.68f};
    const float fy[] = {0.30f, 0.08f, 0.26f, 0.72f, 0.78f, 0.10f};
    for (int i = 0; i < 6; ++i)
      fill_rect(img, fx[i] * W, fy[i] * H, fx[i] * W + 70.f * s, fy[i] * H + 26.f * s, patch);

    // Buildings (one per quadrant, windows facing the roads).
    struct B { float x0, y0, x1, y1; Color roof; };
    const B buildings[] = {
        {0.05f, 0.06f, 0.20f, 0.18f, {96, 102, 112}},
        {0.62f, 0.05f, 0.80f, 0.16f, {118, 96, 84}},
        {0.05f, 0.62f, 0.19f, 0.76f, {88, 98, 108}},
        {0.64f, 0.64f, 0.82f, 0.78f, {104, 100, 94}},
    };
    for (const B& b : buildings) {
      const float x0 = b.x0 * W, y0 = b.y0 * H, x1 = b.x1 * W, y1 = b.y1 * H;
      fill_rect(img, x0, y0, x1, y1, Color{150, 148, 140});
      fill_rect(img, x0 + 5.f * s, y0 + 5.f * s, x1 - 5.f * s, y1 - 5.f * s, b.roof);
      fill_rect(img, x0 + 10.f * s, y0 + 10.f * s, x1 - 10.f * s, y1 - 10.f * s,
                shade(b.roof, 1.18f));
      const Color win{200, 215, 225};
      for (float wy = y0 + 12.f * s; wy < y1 - 12.f * s; wy += 14.f * s)
        for (float wx = x0 + 12.f * s; wx < x1 - 12.f * s; wx += 16.f * s)
          fill_rect(img, wx, wy, wx + 6.f * s, wy + 5.f * s, win);
    }

    // Trees: clustered green discs in each quadrant.
    struct T { float fx, fy, r; };
    const T trees[] = {
        {0.30f, 0.10f, 14.f}, {0.37f, 0.30f, 11.f}, {0.08f, 0.34f, 12.f},
        {0.90f, 0.10f, 13.f}, {0.70f, 0.32f, 11.f}, {0.92f, 0.36f, 12.f},
        {0.08f, 0.88f, 13.f}, {0.32f, 0.70f, 11.f}, {0.05f, 0.60f, 10.f},
        {0.90f, 0.90f, 13.f}, {0.68f, 0.88f, 11.f}, {0.88f, 0.62f, 10.f},
    };
    for (const T& t : trees) {
      const float cx = t.fx * W, cy = t.fy * H, r = t.r * s;
      disc(img, cx, cy, r, Color{44, 92, 48});
      disc(img, cx - r * 0.35f, cy - r * 0.3f, r * 0.62f, Color{58, 110, 58});
      disc(img, cx, cy, r * 0.22f, Color{84, 62, 40});
    }

    // Sidewalk apron under the roads, then the asphalt itself.
    const Color sidewalk{138, 140, 136};
    const Color asphalt{44, 45, 49};
    fill_rect(img, vx0 - 5.f * s, 0, vx1 + 5.f * s, H, sidewalk);
    fill_rect(img, 0, hy0 - 5.f * s, W, hy1 + 5.f * s, sidewalk);
    fill_rect(img, vx0, 0, vx1, H, asphalt);
    fill_rect(img, 0, hy0, W, hy1, asphalt);
    // Corner curb pads.
    const float cp = 9.f * s;
    fill_rect(img, vx0 - cp, hy0 - cp, vx0, hy0, sidewalk);
    fill_rect(img, vx1, hy0 - cp, vx1 + cp, hy0, sidewalk);
    fill_rect(img, vx0 - cp, hy1, vx0, hy1 + cp, sidewalk);
    fill_rect(img, vx1, hy1, vx1 + cp, hy1 + cp, sidewalk);

    const Color white{235, 235, 230};
    const Color yellow{215, 175, 55};
    const float mid_x = 0.5f * (vx0 + vx1);
    const float mid_y = 0.5f * (hy0 + hy1);
    const float stop_off = 32.f * s;
    const float cw = 6.f * s;    // crosswalk band, 6..22 px from the edge
    const float cw_far = 22.f * s;

    // Solid edge lines (outside the crossing road only).
    const float ew_line = 3.f * s;
    fill_rect(img, vx0 + ew_line, 0, vx0 + ew_line + 2.f * s, hy0 - stop_off - cw_far, white);
    fill_rect(img, vx1 - ew_line - 2.f * s, 0, vx1 - ew_line, hy0 - stop_off - cw_far, white);
    fill_rect(img, vx0 + ew_line, hy1 + stop_off + cw_far, vx0 + ew_line + 2.f * s, H, white);
    fill_rect(img, vx1 - ew_line - 2.f * s, hy1 + stop_off + cw_far, vx1 - ew_line, H, white);
    fill_rect(img, 0, hy0 + ew_line, vx0 - stop_off - cw_far, hy0 + ew_line + 2.f * s, white);
    fill_rect(img, 0, hy1 - ew_line - 2.f * s, vx0 - stop_off - cw_far, hy1 - ew_line, white);
    fill_rect(img, vx1 + stop_off + cw_far, hy0 + ew_line, W, hy0 + ew_line + 2.f * s, white);
    fill_rect(img, vx1 + stop_off + cw_far, hy1 - ew_line - 2.f * s, W, hy1 - ew_line, white);

    // Centre-line dashes (kept clear of the intersection and crosswalks).
    const float dash_w = 3.f * s, dash_len = 18.f * s, dash_gap = 14.f * s;
    for (float y = 2.f; y + dash_len < hy0 - stop_off - cw_far; y += dash_len + dash_gap)
      fill_rect(img, mid_x - dash_w * 0.5f, y, mid_x + dash_w * 0.5f, y + dash_len, yellow);
    for (float y = hy1 + stop_off + cw_far; y + dash_len < H; y += dash_len + dash_gap)
      fill_rect(img, mid_x - dash_w * 0.5f, y, mid_x + dash_w * 0.5f, y + dash_len, yellow);
    for (float x = 2.f; x + dash_len < vx0 - stop_off - cw_far; x += dash_len + dash_gap)
      fill_rect(img, x, mid_y - dash_w * 0.5f, x + dash_len, mid_y + dash_w * 0.5f, yellow);
    for (float x = vx1 + stop_off + cw_far; x + dash_len < W; x += dash_len + dash_gap)
      fill_rect(img, x, mid_y - dash_w * 0.5f, x + dash_len, mid_y + dash_w * 0.5f, yellow);

    // Zebra crosswalks on all four sides.
    const float stripe = 7.f * s, pitch = 14.f * s;
    for (float x = vx0 + 3.f * s; x + stripe < vx1 - 2.f * s; x += pitch) {
      fill_rect(img, x, hy0 - cw_far, x + stripe, hy0 - cw, white);       // north
      fill_rect(img, x, hy1 + cw, x + stripe, hy1 + cw_far, white);       // south
    }
    for (float y = hy0 + 3.f * s; y + stripe < hy1 - 2.f * s; y += pitch) {
      fill_rect(img, vx0 - cw_far, y, vx0 - cw, y + stripe, white);       // west
      fill_rect(img, vx1 + cw, y, vx1 + cw_far, y + stripe, white);       // east
    }

    // Stop lines, one per approach lane, just before each crosswalk.
    const float sw = 5.f * s;
    fill_rect(img, mid_x, hy0 - stop_off - sw, vx1 - 2.f * s, hy0 - stop_off, white);  // SB
    fill_rect(img, vx0 + 2.f * s, hy1 + stop_off, mid_x, hy1 + stop_off + sw, white);  // NB
    fill_rect(img, vx0 - stop_off - sw, mid_y, vx0 - stop_off, hy1 - 2.f * s, white);  // EB
    fill_rect(img, vx1 + stop_off, hy0 + 2.f * s, vx1 + stop_off + sw, mid_y, white);  // WB

    // Lane-direction arrows on each approach.
    draw_arrow(img, lane_x(LANE_SB), hy0 - stop_off - 62.f * s, LANE_SB);
    draw_arrow(img, lane_x(LANE_NB), hy1 + stop_off + 62.f * s, LANE_NB);
    draw_arrow(img, vx0 - stop_off - 62.f * s, lane_y(LANE_EB), LANE_EB);
    draw_arrow(img, vx1 + stop_off + 62.f * s, lane_y(LANE_WB), LANE_WB);
  }

  void draw_vehicle(frame& img, const Car& car) const {
    const auto c = centre(car);
    const float cx = c.first, cy = c.second;
    const float s = scale;
    float ax = 0.f, ay = 1.f;  // along (travel), front is +along
    float px = 1.f, py = 0.f;  // across
    switch (car.lane) {
      case LANE_SB: ax = 0.f; ay = 1.f; px = 1.f; py = 0.f; break;
      case LANE_NB: ax = 0.f; ay = -1.f; px = 1.f; py = 0.f; break;
      case LANE_EB: ax = 1.f; ay = 0.f; px = 0.f; py = 1.f; break;
      default: ax = -1.f; ay = 0.f; px = 0.f; py = 1.f; break;
    }
    auto uv_rect = [&](float u0, float v0, float u1, float v1, Color col) {
      const float xs[4] = {cx + ax * u0 + px * v0, cx + ax * u0 + px * v1,
                           cx + ax * u1 + px * v0, cx + ax * u1 + px * v1};
      const float ys[4] = {cy + ay * u0 + py * v0, cy + ay * u0 + py * v1,
                           cy + ay * u1 + py * v0, cy + ay * u1 + py * v1};
      float x0 = xs[0], x1 = xs[0], y0 = ys[0], y1 = ys[0];
      for (int i = 1; i < 4; ++i) {
        x0 = std::min(x0, xs[i]); x1 = std::max(x1, xs[i]);
        y0 = std::min(y0, ys[i]); y1 = std::max(y1, ys[i]);
      }
      fill_rect(img, x0, y0, x1, y1, col);
    };

    const float L = car.length;
    const float body_w = std::max(6.f * s, car.width - 5.f * s);
    const float half_bw = 0.5f * body_w;
    const float half_tw = 0.5f * car.width;  // overall, wheels included

    // Wheels first: black squares protruding from the body sides.
    const float wheel_u = 0.5f * L - 10.f * s;
    const float wheel_l = 9.f * s;
    for (int fu = -1; fu <= 1; fu += 2) {
      for (int fv = -1; fv <= 1; fv += 2) {
        const float uc = static_cast<float>(fu) * wheel_u;
        const float v0 = static_cast<float>(fv) * (half_bw - 2.f * s);
        const float v1 = static_cast<float>(fv) * half_tw;
        uv_rect(uc - 0.5f * wheel_l, std::min(v0, v1), uc + 0.5f * wheel_l,
                std::max(v0, v1), Color{18, 18, 20});
      }
    }

    // Body with softened corners, then a slightly darker outline.
    uv_rect(-0.5f * L, -half_bw, 0.5f * L, half_bw, car.color);
    const float cr = std::min(body_w, L) * 0.20f;
    const float corner_uv[4][2] = {{-0.5f * L + cr, -half_bw + cr},
                                   {-0.5f * L + cr, half_bw - cr},
                                   {0.5f * L - cr, -half_bw + cr},
                                   {0.5f * L - cr, half_bw - cr}};
    for (const auto& q : corner_uv) {
      const float wx = cx + ax * q[0] + px * q[1];
      const float wy = cy + ay * q[0] + py * q[1];
      disc(img, wx, wy, cr, car.color);
    }
    const Color outline = shade(car.color, 0.62f);
    const float ot = 1.6f * s;
    uv_rect(-0.5f * L, -half_bw, 0.5f * L, -half_bw + ot, outline);
    uv_rect(-0.5f * L, half_bw - ot, 0.5f * L, half_bw, outline);
    uv_rect(-0.5f * L, -half_bw, -0.5f * L + ot, half_bw, outline);
    uv_rect(0.5f * L - ot, -half_bw, 0.5f * L, half_bw, outline);

    const Color glass{36, 48, 62};
    if (car.class_id == 5) {
      // Bus: window bands along both sides, wide front windshield, light roof.
      uv_rect(-0.38f * L, -half_bw + 5.f * s, 0.30f * L, half_bw - 5.f * s,
              shade(car.color, 1.08f));
      const Color win{120, 155, 180};
      for (float u = -0.36f * L; u < 0.26f * L; u += 13.f * s) {
        uv_rect(u, half_bw - 6.5f * s, u + 8.f * s, half_bw - 2.f * s, win);
        uv_rect(u, -half_bw + 2.f * s, u + 8.f * s, -half_bw + 6.5f * s, win);
      }
      uv_rect(0.34f * L, -half_bw + 3.f * s, 0.46f * L, half_bw - 3.f * s, glass);
    } else {
      // Car: windshield band near the front, smaller rear window, roof panel.
      uv_rect(0.16f * L, -half_bw + 3.f * s, 0.30f * L, half_bw - 3.f * s, glass);
      uv_rect(-0.34f * L, -half_bw + 3.f * s, -0.24f * L, half_bw - 3.f * s,
              shade(glass, 1.25f));
      uv_rect(-0.18f * L, -half_bw + 4.f * s, 0.10f * L, half_bw - 4.f * s,
              shade(car.color, 1.18f));
    }
    // Headlights.
    const Color lamp{245, 235, 170};
    uv_rect(0.5f * L - 4.f * s, -half_bw + 2.f * s, 0.5f * L - 1.5f * s,
            -half_bw + 6.f * s, lamp);
    uv_rect(0.5f * L - 4.f * s, half_bw - 6.f * s, 0.5f * L - 1.5f * s,
            half_bw - 2.f * s, lamp);
  }

  void draw_ped(frame& img, const Ped& p) const {
    const float s = scale;
    disc(img, p.x + 2.f * s, p.y + 2.f * s, 8.f * s, Color{40, 44, 40});  // shadow
    fill_rect(img, p.x - 8.f * s, p.y - 6.f * s, p.x + 8.f * s, p.y + 6.f * s, p.shirt);
    disc(img, p.x, p.y, 5.5f * s, Color{232, 190, 150});  // head
    disc(img, p.x - static_cast<float>(p.dir) * 1.5f * s, p.y - 1.f * s, 3.5f * s,
         Color{92, 62, 42});  // hair
  }

  sim_frame render() {
    sim_frame out;
    out.img.width = W;
    out.img.height = H;
    out.img.rgb.assign(static_cast<std::size_t>(W) * H * 3, 0);
    draw_static(out.img);
    for (const Car& c : cars) {
      if (c.waiting) continue;
      const auto ctr0 = centre(c);
      if (!std::isfinite(ctr0.first) || !std::isfinite(ctr0.second)) continue;  // audit slice17: skip poisoned entities
      if (!std::isfinite(c.pos) || !std::isfinite(c.speed)) continue;
      draw_vehicle(out.img, c);
      const auto ctr = centre(c);
      const float vw = vertical(c.lane) ? c.width : c.length;
      const float vh = vertical(c.lane) ? c.length : c.width;
      float x0 = ctr.first - 0.5f * vw, x1 = ctr.first + 0.5f * vw;
      float y0 = ctr.second - 0.5f * vh, y1 = ctr.second + 0.5f * vh;
      if (x1 <= 0.f || y1 <= 0.f || x0 >= W || y0 >= H) continue;  // fully offscreen
      detection d;
      d.x0 = std::max(0.f, x0); d.x1 = std::min(static_cast<float>(W), x1);
      d.y0 = std::max(0.f, y0); d.y1 = std::min(static_cast<float>(H), y1);
      if (d.x1 <= d.x0 || d.y1 <= d.y0) continue;
      d.class_id = c.class_id;
      d.confidence = 0.95f;
      out.ground_truth.push_back(d);
    }
    for (const Ped& p : peds) {
      if (!std::isfinite(p.x) || !std::isfinite(p.y)) continue;  // audit slice17
      draw_ped(out.img, p);
      const float pw = 18.f * scale, ph = 17.f * scale;  // matches drawn body+head+shadow extent (audit L5/L9)
      float x0 = p.x - 0.5f * pw, x1 = p.x + 0.5f * pw;
      float y0 = p.y - 0.5f * ph, y1 = p.y + 0.5f * ph;
      if (x1 <= 0.f || y1 <= 0.f || x0 >= W || y0 >= H) continue;
      detection d;
      d.x0 = std::max(0.f, x0); d.x1 = std::min(static_cast<float>(W), x1);
      d.y0 = std::max(0.f, y0); d.y1 = std::min(static_cast<float>(H), y1);
      if (d.x1 <= d.x0 || d.y1 <= d.y0) continue;
      d.class_id = 0;
      d.confidence = 0.95f;
      out.ground_truth.push_back(d);
    }
    return out;
  }
};

sim_scene::sim_scene(int width, int height, scenario initial)
    : p_(new impl(std::max(160, width), std::max(120, height), initial)) {}  // min-size clamp (audit L8)

// The header declares ~sim_scene(); this definition deletes the pimpl here,
// the only TU that knows the complete type. (Audit L7: earlier comment was stale.)
sim_scene::~sim_scene() { delete p_; }

sim_frame sim_scene::step(float dt_s, const std::string& ns_light,
                          const std::string& ew_light) {
  if (p_ == nullptr) {
    sim_frame empty;
    return empty;
  }
  return p_->step_frame(dt_s, ns_light, ew_light);
}

void sim_scene::set_scenario(scenario s) {
  if (p_ != nullptr) p_->apply_scenario(s);
}

scenario sim_scene::get_scenario() const {
  return (p_ != nullptr) ? p_->scen : scenario::normal;
}

}  // namespace signaleye
