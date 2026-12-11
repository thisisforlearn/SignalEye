// SignalEye - Copyright (C) 2026 Vaibhav
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <vector>
#include "types.hpp"

namespace signaleye {

// Simple IoU tracker (SORT-lite): greedy IoU matching, constant-velocity
// prediction, tiny memory. Velocities are PIXELS PER SECOND (dt-normalized),
// so "stopped" means the same thing at any inference rate.
class tracker {
 public:
  explicit tracker(float iou_match = 0.25f, int max_missed = 6, float stopped_px_per_sec = 8.f)
      : iou_match_(iou_match), stopped_thr_(stopped_px_per_sec), max_missed_(max_missed) {}
  void update(const std::vector<detection>& dets, float dt_s);
  const std::vector<track>& tracks() const { return tracks_; }
  void reset() { tracks_.clear(); next_id_ = 1; }

 private:
  float iou_match_, stopped_thr_;
  int max_missed_, next_id_ = 1;
  std::vector<track> tracks_;
};

float bbox_iou(const detection& a, const detection& b);

}  // namespace signaleye
