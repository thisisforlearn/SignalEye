// SignalEye - Copyright (C) 2026 Vaibhav
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <string>
#include <vector>
#include "config.hpp"
#include "types.hpp"

namespace signaleye {

enum class phase { ns_green, ns_yellow, all_red_to_ew, ew_green, ew_yellow, all_red_to_ns };

inline const char* phase_name(phase p) {
  switch (p) {
    case phase::ns_green: return "NS_GREEN";
    case phase::ns_yellow: return "NS_YELLOW";
    case phase::all_red_to_ew: return "ALL_RED_TO_EW";
    case phase::ew_green: return "EW_GREEN";
    case phase::ew_yellow: return "EW_YELLOW";
    case phase::all_red_to_ns: return "ALL_RED_TO_NS";
  }
  return "UNKNOWN";
}

// Adaptive 2-phase controller.
//  - demand = any vehicle track assigned to that axis (NS approaches N+S, EW E+W)
//  - green extends (to max) while its own axis still has demand and the other
//    axis has none; switches at min-green once the other axis demands and its
//    own queue has cleared (or at max-green regardless). Fixed yellow +
//    all-red clearance always run. Manual/emergency overrides are time-boxed.
class signal_controller {
 public:
  explicit signal_controller(const config& cfg) : cfg_(cfg) {}
  // Called every pipeline tick. ns_demand/ew_demand are vehicle counts per axis.
  void tick(float dt_s, int ns_demand, int ew_demand);
  phase get_phase() const { return phase_; }
  std::string ns_color() const;  // "G" | "Y" | "R"
  std::string ew_color() const;
  float countdown_s() const;     // seconds left in current state (approx)
  float state_elapsed() const { return state_t_; }

  void set_manual(const std::string& m);  // "", "manual_ns", "manual_ew", "all_red", "auto"
  void trigger_emergency(float seconds = 60.f);
  void call_pedestrian();
  const std::string& mode() const { return mode_; }  // AI | MANUAL | EMERGENCY
  const std::string& manual_target() const { return manual_target_; }
  bool pedestrian_active() const { return ped_t_ > 0; }

 private:
  void enter(phase p);
  void step_toward(bool want_ns, bool hold_all_red);
  const config& cfg_;
  phase phase_ = phase::ns_green;
  float state_t_ = 0;
  std::string mode_ = "AI";
  std::string manual_target_;
  float emergency_t_ = 0;
  float ped_t_ = 0;            // remaining pedestrian walk time
};

// ---- zones ----
// Approach ids: "NS_N" (from north, heading south), "NS_S", "EW_E", "EW_W", "" unknown.
std::string assign_approach(const track& t, const config& cfg, int w, int h);
bool in_intersection(const track& t, const config& cfg, int w, int h, float margin = 1.25f);
// Did center cross this approach's stop line between prev_c and new_c (normalized coords)?
bool crossed_stop_line(const std::string& approach, float prev_cx, float prev_cy,
                       float new_cx, float new_cy, const config& cfg);
bool is_ns_approach(const std::string& a);

}  // namespace signaleye
