// SignalEye - Copyright (C) 2026 Vaibhav
// SPDX-License-Identifier: GPL-3.0-or-later
#include "sources.hpp"
#include <chrono>
#include <iostream>
#include <thread>
#include <httplib.h>
#include "util.hpp"

namespace signaleye {

scenario scenario_from_string(const std::string& s, scenario dflt) {
  if (s == "redlight") return scenario::redlight;
  if (s == "accident") return scenario::accident;
  if (s == "queue") return scenario::queue;
  if (s == "normal") return scenario::normal;
  return dflt;
}
const char* scenario_name(scenario s) {
  switch (s) {
    case scenario::redlight: return "redlight";
    case scenario::accident: return "accident";
    case scenario::queue: return "queue";
    default: return "normal";
  }
}

sim_source::sim_source(const config& cfg, scenario s) : cfg_(cfg) {
  scene_ = std::make_unique<sim_scene>(cfg.sim_width, cfg.sim_height, s);
}
void sim_source::set_scenario(scenario s) { scene_->set_scenario(s); }
bool sim_source::next(frame& f) {
  // Absolute pacing: 33ms sim step per wall-clock budget (sim_speed scales the
  // simulated dt inside the scene), no drift accumulation under load spikes.
  auto now = std::chrono::steady_clock::now();
  if (!deadline_init_) { next_deadline_ = now; deadline_init_ = true; }
  float dt = 0.033f * cfg_.sim_speed;
  auto sf = scene_->step(dt, ns_, ew_);
  f = std::move(sf.img);
  gt_ = std::move(sf.ground_truth);
  next_deadline_ += std::chrono::milliseconds(33);
  auto after = std::chrono::steady_clock::now();
  if (next_deadline_ > after) {
    std::this_thread::sleep_until(next_deadline_);
  } else if (next_deadline_ < after - std::chrono::milliseconds(250)) {
    next_deadline_ = after;  // fell far behind: resync instead of burst-catching-up
  }
  return !f.empty();
}

bool image_source::next(frame& f) {
  if (!tried_) {
    tried_ = true;
    loaded_ = util::decode_image_file(path_, cached_);
    if (!loaded_) std::cerr << "[source] cannot load image: " << path_ << "\n";
  }
  if (!loaded_) {
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    return false;
  }
  f = cached_;
  std::this_thread::sleep_for(std::chrono::milliseconds(120));
  return true;
}

esp32_source::esp32_source(std::string base_url, int interval_ms, std::string token)
    : token_(std::move(token)), interval_ms_(interval_ms) {
  auto u = util::parse_http_url(base_url);
  url_ok_ = u.ok && !u.tls;
  host_ = u.host;
  port_ = u.port;
  base_prefix_ = u.path;
  while (base_prefix_.size() > 1 && base_prefix_.back() == '/') base_prefix_.pop_back();
  if (base_prefix_ == "/") base_prefix_.clear();
  if (!url_ok_) std::cerr << "[source] invalid esp32_url (http://host required): " << base_url << "\n";
}

bool esp32_source::next(frame& f) {
  if (!url_ok_) { std::this_thread::sleep_for(std::chrono::milliseconds(500)); return false; }
  httplib::Client cli(host_, port_);
  cli.set_connection_timeout(2, 0);
  cli.set_read_timeout(3, 0);
  httplib::Headers h;
  if (!token_.empty()) h.emplace("X-SignalEye-Token", token_);
  // Streaming capped download (audit slice11 M): httplib's Client has no
  // payload cap, so the receiver aborts the transfer past 8 MiB.
  std::string body;
  bool overflow = false;
  auto receiver = [&body, &overflow](const char* data, size_t len) {
    if (body.size() + len > 8 * 1024 * 1024) { overflow = true; return false; }
    body.append(data, len);
    return true;
  };
  auto res = cli.Get(base_prefix_ + "/capture", h, receiver);
  bool ok = res && res->status == 200 && !overflow && !body.empty() &&
            util::decode_jpeg_memory((const uint8_t*)body.data(), body.size(), f);
  std::this_thread::sleep_for(std::chrono::milliseconds(interval_ms_));
  return ok;
}

std::unique_ptr<source> make_source(const config& cfg) {
  if (cfg.source == "esp32") {
    std::cout << "[source] ESP32-CAM stills from " << cfg.esp32_url << "\n";
    return std::make_unique<esp32_source>(cfg.esp32_url, cfg.capture_interval_ms, cfg.esp32_token);
  }
  if (cfg.source == "image") {
    std::cout << "[source] looping image " << cfg.image_path << "\n";
    return std::make_unique<image_source>(cfg.image_path);
  }
  std::cout << "[source] SIMULATED toy intersection (scenario=" << cfg.scenario << ")\n";
  return std::make_unique<sim_source>(cfg, scenario_from_string(cfg.scenario));
}

}  // namespace signaleye
