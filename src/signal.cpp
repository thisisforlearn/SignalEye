// SignalEye - Copyright (C) 2026 Vaibhav
// SPDX-License-Identifier: GPL-3.0-or-later
#include "signal.hpp"
#include <cmath>
#include <iostream>

namespace signaleye {

void signal_controller::enter(phase p) { phase_ = p; state_t_ = 0; }

std::string signal_controller::ns_color() const {
  switch (phase_) {
    case phase::ns_green: return "G";
    case phase::ns_yellow: return "Y";
    default: return "R";
  }
}
std::string signal_controller::ew_color() const {
  switch (phase_) {
    case phase::ew_green: return "G";
    case phase::ew_yellow: return "Y";
    default: return "R";
  }
}
float signal_controller::countdown_s() const {
  switch (phase_) {
    case phase::ns_green: case phase::ew_green: return cfg_.max_green_s - state_t_;
    case phase::ns_yellow: case phase::ew_yellow: return cfg_.yellow_s - state_t_;
    default: return cfg_.all_red_s - state_t_;
  }
}
void signal_controller::set_manual(const std::string& m) {
  if (m.empty() || m == "auto") { mode_ = "AI"; manual_target_.clear(); }
  else if (m == "manual_ns" || m == "manual_ew" || m == "all_red") { mode_ = "MANUAL"; manual_target_ = m; }
  else {
    // Audit LOW: unknown targets must not freeze the controller in MANUAL.
    std::cerr << "[signal] WARNING ignoring unknown manual target: " << m << "\n";
  }
}
void signal_controller::trigger_emergency(float seconds) { mode_ = "EMERGENCY"; emergency_t_ = seconds; }
void signal_controller::call_pedestrian() { ped_t_ = cfg_.ped_walk_s; }

// Legal stepping toward a target green axis from ANY phase:
//   other green -> other yellow -> all-red -> target green
//   own yellow  -> all-red -> target green (re-served legally, never deadlocks)
//   all-red (either label) -> target green once clearance elapsed
//   target green -> hold
// Same table serves manual targets and the emergency/all-red hold
// (target = none -> hold in all-red).
void signal_controller::step_toward(bool want_ns, bool hold_all_red) {
  auto green_of = [&](bool ns) { return ns ? phase::ns_green : phase::ew_green; };
  auto yellow_of = [&](bool ns) { return ns ? phase::ns_yellow : phase::ew_yellow; };
  bool is_green_ns = phase_ == phase::ns_green;
  bool is_green_ew = phase_ == phase::ew_green;
  bool is_yellow_ns = phase_ == phase::ns_yellow;
  bool is_yellow_ew = phase_ == phase::ew_yellow;
  bool is_allred = phase_ == phase::all_red_to_ns || phase_ == phase::all_red_to_ew;
  if (hold_all_red) {
    if (is_green_ns) enter(phase::ns_yellow);
    else if (is_green_ew) enter(phase::ew_yellow);
    else if (is_yellow_ns && state_t_ >= cfg_.yellow_s) enter(phase::all_red_to_ns);
    else if (is_yellow_ew && state_t_ >= cfg_.yellow_s) enter(phase::all_red_to_ns);
    return;
  }
  if (want_ns) {
    if (is_green_ew) enter(phase::ew_yellow);
    else if (is_yellow_ew && state_t_ >= cfg_.yellow_s) enter(phase::all_red_to_ns);
    else if (is_yellow_ns && state_t_ >= cfg_.yellow_s) enter(phase::all_red_to_ns);
    else if (is_allred && state_t_ >= cfg_.all_red_s) enter(green_of(true));
  } else {
    if (is_green_ns) enter(phase::ns_yellow);
    else if (is_yellow_ns && state_t_ >= cfg_.yellow_s) enter(phase::all_red_to_ew);
    else if (is_yellow_ew && state_t_ >= cfg_.yellow_s) enter(phase::all_red_to_ew);
    else if (is_allred && state_t_ >= cfg_.all_red_s) enter(green_of(false));
  }
  (void)yellow_of;
}

void signal_controller::tick(float dt_s, int ns_demand, int ew_demand) {
  state_t_ += dt_s;
  if (ped_t_ > 0) ped_t_ -= dt_s;
  if (mode_ == "EMERGENCY") {
    step_toward(true, true);  // green -> yellow -> all-red hold, never instant red
    emergency_t_ -= dt_s;
    if (emergency_t_ <= 0) mode_ = "AI";  // AI resumes from current (legal) phase
    return;
  }
  if (mode_ == "MANUAL") {
    if (manual_target_ == "all_red") step_toward(true, true);
    else if (manual_target_ == "manual_ns") step_toward(true, false);
    else if (manual_target_ == "manual_ew") step_toward(false, false);
    return;
  }
  // AI mode
  switch (phase_) {
    case phase::ns_yellow:
      if (state_t_ >= cfg_.yellow_s) enter(phase::all_red_to_ew);
      break;
    case phase::ew_yellow:
      if (state_t_ >= cfg_.yellow_s) enter(phase::all_red_to_ns);
      break;
    case phase::all_red_to_ew:
      if (state_t_ >= cfg_.all_red_s) enter(phase::ew_green);
      break;
    case phase::all_red_to_ns:
      if (state_t_ >= cfg_.all_red_s) enter(phase::ns_green);
      break;
    case phase::ns_green: {
      bool other = ew_demand > 0 || ped_t_ > 0;
      bool own = ns_demand > 0;
      if (state_t_ >= cfg_.max_green_s) enter(phase::ns_yellow);
      else if (state_t_ >= cfg_.min_green_s && other && !own) enter(phase::ns_yellow);
      else if (state_t_ >= cfg_.min_green_s && other && own && state_t_ >= cfg_.max_green_s * 0.7f) enter(phase::ns_yellow);
      break;
    }
    case phase::ew_green: {
      bool other = ns_demand > 0;
      bool own = ew_demand > 0;
      if (ped_t_ > 0) other = true;
      if (state_t_ >= cfg_.max_green_s) enter(phase::ew_yellow);
      else if (state_t_ >= cfg_.min_green_s && other && !own) enter(phase::ew_yellow);
      else if (state_t_ >= cfg_.min_green_s && other && own && state_t_ >= cfg_.max_green_s * 0.7f) enter(phase::ew_yellow);
      break;
    }
  }
}

// ---- zones ----
bool is_ns_approach(const std::string& a) { return a.rfind("NS", 0) == 0; }

static bool in_band(float v, float lo, float hi) { return v >= lo && v <= hi; }

std::string assign_approach(const track& t, const config& cfg, int w, int h) {
  if (w <= 0 || h <= 0) return "";
  float cx = t.det.cx() / w, cy = t.det.cy() / h;
  bool in_v = in_band(cx, cfg.inter_x0 - 0.12f, cfg.inter_x1 + 0.12f);
  bool in_h = in_band(cy, cfg.inter_y0 - 0.12f, cfg.inter_y1 + 0.12f);
  if (in_v && !in_h) return cy < 0.5f ? "NS_N" : "NS_S";
  if (in_h && !in_v) return cx < 0.5f ? "EW_W" : "EW_E";
  // central square / corners: heading first (px/s), then position
  float ax = std::fabs(t.vx), ay = std::fabs(t.vy);
  if (t.speed > 5.f) {
    if (ay >= ax) return t.vy >= 0 ? "NS_N" : "NS_S";   // moving south => came from north
    return t.vx >= 0 ? "EW_W" : "EW_E";
  }
  if (ay >= ax) return cy < 0.5f ? "NS_N" : "NS_S";
  return cx < 0.5f ? "EW_W" : "EW_E";
}

bool in_intersection(const track& t, const config& cfg, int w, int h, float margin) {
  if (w <= 0 || h <= 0) return false;
  float cx = t.det.cx() / w, cy = t.det.cy() / h;
  float ccx = (cfg.inter_x0 + cfg.inter_x1) * 0.5f, ccy = (cfg.inter_y0 + cfg.inter_y1) * 0.5f;
  float hx = (cfg.inter_x1 - cfg.inter_x0) * 0.5f * margin;
  float hy = (cfg.inter_y1 - cfg.inter_y0) * 0.5f * margin;
  return cx >= ccx - hx && cx <= ccx + hx && cy >= ccy - hy && cy <= ccy + hy;
}

bool crossed_stop_line(const std::string& approach, float px, float py, float nx, float ny, const config& cfg) {
  // Center-based utility (unit-tested); the engine uses front-edge logic.
  if (approach == "NS_N") { float line = 0.5f - cfg.stop_ns; return py < line && ny >= line; }
  if (approach == "NS_S") { float line = 0.5f + cfg.stop_ns; return py > line && ny <= line; }
  if (approach == "EW_W") { float line = 0.5f - cfg.stop_ew; return px < line && nx >= line; }
  if (approach == "EW_E") { float line = 0.5f + cfg.stop_ew; return px > line && nx <= line; }
  return false;
}

}  // namespace signaleye
