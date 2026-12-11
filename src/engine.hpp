// SignalEye - Copyright (C) 2026 Vaibhav
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <chrono>
#include <deque>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>
#include "config.hpp"
#include "signal.hpp"
#include "types.hpp"

namespace signaleye {

struct event_record {
  int id = 0;
  std::string time_iso;
  std::string type;        // RED_LIGHT | ACCIDENT | PEDESTRIAN
  std::string plate;       // may be empty
  std::string description;
  float confidence = 0;
  std::string image;       // "evidence/evt_0001.jpg" or ""
  std::string clip;        // "evidence/evt_0001.avi" or "" (filled when clip finishes)
};

// Event logic = persistence + geometry + OUR OWN signal state. Nothing fires
// from a single frame. Evidence: annotated JPEG immediately, 3-5s AVI clip
// when its post-roll completes (clip_ready queue -> main dispatches alerts
// only then, so clips are never empty in alerts). Optional plate OCR.
class engine {
 public:
  explicit engine(const config& cfg);
  ~engine();
  void push_frame(const std::vector<uint8_t>& jpeg, double now_s);
  // Per inference. Returns newly fired events (clip still pending for these).
  std::vector<event_record> tick(const frame& img, const std::vector<track>& tracks,
                                 const signal_controller& sig, double now_s, float dt_infer_s);
  // Events whose clips just finished (dispatch these externally). Drains queue.
  std::vector<event_record> take_clip_ready();
  // Finish pending clips whose deadline passed (call even when source is down).
  void tick_idle(double now_s);
  // Force-finish all pending clips (shutdown flush).
  void finish_all_clips(double now_s);
  const std::vector<event_record>& events() const { return events_; }
  unsigned long long revision() const { return revision_; }

 private:
  struct pending_clip { int event_id; double deadline_s; std::vector<std::vector<uint8_t>> frames;
                        std::vector<double> times; int w, h; };
  event_record make_event(const std::string& type, const std::string& desc, float conf,
                          const frame& img, const std::vector<const track*>& highlight, double now_s);
  void finish_pending_clips(double now_s, bool force);
  std::string read_plate(const track& t, const frame& img);

  const config& cfg_;
  std::vector<event_record> events_;
  std::vector<event_record> clip_ready_;
  unsigned long long revision_ = 0;  // bumped on any events_ mutation (dashboard refresh)
  int next_id_ = 1;

  std::deque<std::pair<double, std::vector<uint8_t>>> ring_;
  std::vector<pending_clip> pending_;
  int frame_w_ = 0, frame_h_ = 0;

  std::map<int, detection> prev_box_;                  // raw previous box per track
  std::map<int, double> red_since_;                    // front first seen approaching under red
  struct red_cand { double t = 0; float cx = 0, cy = 0; std::string appr; };
  std::map<int, red_cand> red_cand_;                   // crossing awaiting live confirmation
  std::set<int> redlight_fired_tracks_;
  std::map<int, double> last_moving_;                  // last time speed > 15 px/s
  std::map<std::pair<int, int>, int> accident_confirm_;
  double accident_cooldown_until_ = -1;
  std::map<int, int> pedestrian_confirm_;
  std::set<int> pedestrian_fired_tracks_;

  std::map<int, std::vector<std::string>> plate_votes_;
  std::map<int, double> last_plate_try_;
  struct plate_impl;
  std::unique_ptr<plate_impl> plate_;
};

bool validate_indian_plate(std::string& plate);

}  // namespace signaleye
