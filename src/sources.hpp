// SignalEye - Copyright (C) 2026 Vaibhav
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <chrono>
#include <memory>
#include <string>
#include <vector>
#include "config.hpp"
#include "detector.hpp"
#include "sim/sim_scene.hpp"
#include "types.hpp"

namespace signaleye {

class source {
 public:
  virtual ~source() = default;
  virtual bool next(frame& f) = 0;
  virtual std::vector<detection> ground_truth() const { return {}; }
  virtual const char* name() const = 0;
  virtual void set_scenario(scenario) {}
  virtual scenario get_scenario() const { return scenario::normal; }
};

class sim_source : public source {
 public:
  sim_source(const config& cfg, scenario s);
  sim_source(const sim_source&) = delete;              // audit slice11 L1: no movable-from null scene_
  sim_source& operator=(const sim_source&) = delete;
  sim_source(sim_source&&) = delete;
  sim_source& operator=(sim_source&&) = delete;
  bool next(frame& f) override;
  std::vector<detection> ground_truth() const override { return gt_; }
  const char* name() const override { return "SIM"; }
  void set_scenario(scenario s) override;
  scenario get_scenario() const override { return scene_->get_scenario(); }
  void set_lights(std::string ns, std::string ew) { ns_ = std::move(ns); ew_ = std::move(ew); }
 private:
  std::unique_ptr<sim_scene> scene_;
  std::vector<detection> gt_;
  std::string ns_ = "G", ew_ = "R";
  const config& cfg_;
  std::chrono::steady_clock::time_point next_deadline_{};
  bool deadline_init_ = false;
};

class image_source : public source {
 public:
  explicit image_source(std::string path) : path_(std::move(path)) {}
  bool next(frame& f) override;
  const char* name() const override { return "IMAGE"; }
 private:
  std::string path_;
  frame cached_;
  bool loaded_ = false;
  bool tried_ = false;
};

class esp32_source : public source {
 public:
  esp32_source(std::string base_url, int interval_ms, std::string token = "");
  bool next(frame& f) override;
  const char* name() const override { return "ESP32"; }
  bool url_ok() const { return url_ok_; }
 private:
  std::string host_;
  std::string base_prefix_;
  std::string token_;
  int port_ = 80;
  bool url_ok_ = false;
  int interval_ms_;
};

std::unique_ptr<source> make_source(const config& cfg);
scenario scenario_from_string(const std::string& s, scenario dflt = scenario::normal);
const char* scenario_name(scenario s);

}  // namespace signaleye
