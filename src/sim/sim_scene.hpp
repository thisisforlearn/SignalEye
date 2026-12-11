// SignalEye - Copyright (C) 2026 Vaibhav
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// FROZEN INTERFACE implemented by the simulation subagent (src/sim/sim_scene.cpp).
// Top-down synthetic toy intersection rendered into an RGB frame, with
// ground-truth boxes. Used to test the full pipeline without hardware.
// Cars must obey the light colors passed to step() (stop at stop lines on
// red/yellow) EXCEPT in the "redlight" scenario where one car runs the red,
// and in the "accident" scenario where two cars collide mid-intersection
// and stop overlapping. Deterministic (fixed seed), no randomness over time.
#include <string>
#include <vector>
#include "types.hpp"

namespace signaleye {

enum class scenario { normal, redlight, accident, queue };

struct sim_frame {
  frame img;
  std::vector<detection> ground_truth;  // confidence set to 0.95
};

class sim_scene {
 public:
  sim_scene(int width, int height, scenario initial);
  ~sim_scene();
  sim_scene(const sim_scene&) = delete;
  sim_scene& operator=(const sim_scene&) = delete;
  // ns_light / ew_light: "G", "Y" or "R" current colors for the NS / EW groups.
  sim_frame step(float dt_s, const std::string& ns_light, const std::string& ew_light);
  void set_scenario(scenario s);
  scenario get_scenario() const;

 private:
  struct impl;
  // pimpl via a heap box declared in the .cpp through a void* would complicate
  // the frozen header; instead the .cpp defines members through this struct.
  impl* p_;
};

}  // namespace signaleye
