// SignalEye - Copyright (C) 2026 Vaibhav
// SPDX-License-Identifier: GPL-3.0-or-later
#include "tracker.hpp"
#include <algorithm>
#include <cmath>

namespace signaleye {

float bbox_iou(const detection& a, const detection& b) {
  float x0 = std::max(a.x0, b.x0), y0 = std::max(a.y0, b.y0);
  float x1 = std::min(a.x1, b.x1), y1 = std::min(a.y1, b.y1);
  float inter = std::max(0.f, x1 - x0) * std::max(0.f, y1 - y0);
  float ua = a.w() * a.h(), ub = b.w() * b.h();
  float uni = ua + ub - inter;
  return uni > 0 ? inter / uni : 0.f;
}

void tracker::update(const std::vector<detection>& dets, float dt_s) {
  dt_s = std::clamp(dt_s, 0.005f, 2.f);
  struct cand { float iou; size_t ti, di; };
  std::vector<cand> cands;
  for (size_t t = 0; t < tracks_.size(); t++) {
    // predict over (missed+1) inference intervals at px/s velocity
    float steps = (float)(tracks_[t].missed + 1);
    detection pred = tracks_[t].det;
    pred.x0 += tracks_[t].vx * dt_s * steps; pred.x1 += tracks_[t].vx * dt_s * steps;
    pred.y0 += tracks_[t].vy * dt_s * steps; pred.y1 += tracks_[t].vy * dt_s * steps;
    for (size_t d = 0; d < dets.size(); d++) {
      if (dets[d].class_id != tracks_[t].det.class_id && !(is_vehicle(dets[d].class_id) && is_vehicle(tracks_[t].det.class_id))) continue;
      float v = bbox_iou(pred, dets[d]);
      if (v >= iou_match_) cands.push_back({v, t, d});
    }
  }
  std::sort(cands.begin(), cands.end(), [](const cand& a, const cand& b) { return a.iou > b.iou; });
  std::vector<char> t_used(tracks_.size(), 0), d_used(dets.size(), 0);
  for (auto& c : cands) {
    if (t_used[c.ti] || d_used[c.di]) continue;
    t_used[c.ti] = d_used[c.di] = 1;
    track& tr = tracks_[c.ti];
    float gap_dt = dt_s * (float)(tr.missed + 1);
    float nvx = (dets[c.di].cx() - tr.det.cx()) / gap_dt;
    float nvy = (dets[c.di].cy() - tr.det.cy()) / gap_dt;
    tr.vx = tr.vx * 0.6f + nvx * 0.4f;
    tr.vy = tr.vy * 0.6f + nvy * 0.4f;
    tr.speed = std::sqrt(tr.vx * tr.vx + tr.vy * tr.vy);
    tr.det = dets[c.di];
    tr.missed = 0;
    tr.seen_count++;
    tr.age_frames++;
    if (tr.speed < stopped_thr_) { tr.stopped = true; tr.stop_duration_s += gap_dt; }
    else { tr.stopped = false; tr.stop_duration_s = 0; }
  }
  for (size_t t = 0; t < tracks_.size(); t++) {
    if (!t_used[t]) {
      tracks_[t].missed++;
      tracks_[t].age_frames++;
      tracks_[t].vx *= 0.7f; tracks_[t].vy *= 0.7f;
      tracks_[t].speed = std::sqrt(tracks_[t].vx * tracks_[t].vx + tracks_[t].vy * tracks_[t].vy);
      if (tracks_[t].speed < stopped_thr_) tracks_[t].stopped = true;
    }
  }
  for (size_t d = 0; d < dets.size(); d++) {
    if (d_used[d]) continue;
    track tr;
    tr.id = next_id_++;
    tr.det = dets[d];
    tr.seen_count = 1;
    tr.age_frames = 1;
    tracks_.push_back(tr);
  }
  tracks_.erase(std::remove_if(tracks_.begin(), tracks_.end(),
                                 [&](const track& t) { return t.missed > max_missed_; }),
                tracks_.end());
}

}  // namespace signaleye
