// SignalEye - Copyright (C) 2026 Vaibhav
// SPDX-License-Identifier: GPL-3.0-or-later
#include "config.hpp"
#include <json.hpp>
#include <fstream>
#include <iostream>

namespace signaleye {
using nlohmann::json;

static std::string get_s(const json& j, const char* k, const std::string& d) {
  auto it = j.find(k);
  return (it != j.end() && it->is_string()) ? it->get<std::string>() : d;
}
static float get_f(const json& j, const char* k, float d) {
  auto it = j.find(k);
  if (it == j.end() || !it->is_number()) return d;
  try { return it->get<float>(); } catch (...) { return d; }
}
static int get_i(const json& j, const char* k, int d) {
  auto it = j.find(k);
  if (it == j.end() || !it->is_number()) return d;
  try { return it->get<int>(); } catch (...) { return d; }
}

config load_config(const std::string& path) {
  config c;
  std::ifstream in(path);
  if (!in) {
    std::cout << "[config] no file at " << path << " - using built-in defaults\n";
    return c;
  }
  json j;
  try {
    in >> j;
  } catch (const std::exception& e) {
    std::cerr << "[config] WARNING parse failed (" << e.what() << ") - using defaults, ALERTS MAY BE OFF\n";
    c.valid = false;
    return c;
  }
  auto clampf = [](float v, float lo, float hi, const char* name) {
    if (!std::isfinite(v) || v < lo || v > hi) {
      std::cerr << "[config] WARNING " << name << "=" << v << " out of range [" << lo << "," << hi << "] - clamped\n";
      if (!std::isfinite(v)) return lo;
      return v < lo ? lo : hi;
    }
    return v;
  };
  auto clampi = [&](int v, int lo, int hi, const char* name) { return (int)clampf((float)v, (float)lo, (float)hi, name); };
  if (auto it = j.find("camera"); it != j.end()) {
    c.source = get_s(*it, "source", c.source);
    c.esp32_url = get_s(*it, "esp32_url", c.esp32_url);
    c.image_path = get_s(*it, "image_path", c.image_path);
  c.capture_interval_ms = (int)clampf((float)get_i(*it, "capture_interval_ms", c.capture_interval_ms), 50.f, 5000.f, "camera.capture_interval_ms");
    c.scenario = get_s(*it, "scenario", c.scenario);
    c.sim_width = (int)clampf((float)get_i(*it, "sim_width", c.sim_width), 160.f, 1920.f, "camera.sim_width");
    c.sim_height = (int)clampf((float)get_i(*it, "sim_height", c.sim_height), 120.f, 1080.f, "camera.sim_height");
    c.sim_speed = clampf(get_f(*it, "sim_speed", c.sim_speed), 0.1f, 5.f, "camera.sim_speed");
  }
  if (auto it = j.find("detector"); it != j.end()) {
    c.model_path = get_s(*it, "model_path", c.model_path);
    c.input_size = get_i(*it, "input_size", c.input_size);
    c.confidence = get_f(*it, "confidence", c.confidence);
    c.nms_iou = get_f(*it, "nms_iou", c.nms_iou);
    c.infer_every_frames = get_i(*it, "infer_every_frames", c.infer_every_frames);
    c.ort_threads = get_i(*it, "ort_threads", c.ort_threads);
  }
  if (auto it = j.find("signal"); it != j.end()) {
    c.min_green_s = get_f(*it, "min_green_s", c.min_green_s);
    c.max_green_s = get_f(*it, "max_green_s", c.max_green_s);
    c.yellow_s = get_f(*it, "yellow_s", c.yellow_s);
    c.all_red_s = get_f(*it, "all_red_s", c.all_red_s);
    c.ped_walk_s = get_f(*it, "ped_walk_s", c.ped_walk_s);
  }
  if (auto it = j.find("zones"); it != j.end()) {
    c.inter_x0 = get_f(*it, "inter_x0", c.inter_x0);
    c.inter_y0 = get_f(*it, "inter_y0", c.inter_y0);
    c.inter_x1 = get_f(*it, "inter_x1", c.inter_x1);
    c.inter_y1 = get_f(*it, "inter_y1", c.inter_y1);
    c.stop_ns = get_f(*it, "stop_ns", c.stop_ns);
    c.stop_ew = get_f(*it, "stop_ew", c.stop_ew);
    c.stop_margin = get_f(*it, "stop_margin", c.stop_margin);
  }
  if (auto it = j.find("events"); it != j.end()) {
    c.red_conf = get_f(*it, "red_conf", c.red_conf);
    c.accident_conf = get_f(*it, "accident_conf", c.accident_conf);
    c.accident_stop_s = get_f(*it, "accident_stop_s", c.accident_stop_s);
  }
  if (auto it = j.find("evidence"); it != j.end()) {
    c.evidence_dir = get_s(*it, "evidence_dir", get_s(*it, "dir", c.evidence_dir));
    c.clip_seconds = get_f(*it, "clip_seconds", c.clip_seconds);
  }
  if (auto it = j.find("plate"); it != j.end()) {
    c.plate_model = get_s(*it, "plate_model", get_s(*it, "ocr_model", c.plate_model));
    c.plate_charset = get_s(*it, "plate_charset", get_s(*it, "charset", c.plate_charset));
  }
  if (auto it = j.find("alerts"); it != j.end()) {
    c.webhook_url = get_s(*it, "webhook_url", "");
    c.email_api_url = get_s(*it, "email_api_url", "");
    c.email_api_key = get_s(*it, "email_api_key", "");
    c.email_to = get_s(*it, "email_to", "");
    c.sms_numbers_csv = get_s(*it, "sms_numbers", "");
    if (auto g = it->find("gsm"); g != it->end()) {
      c.gsm_port = get_s(*g, "port", "");
      c.gsm_http_url = get_s(*g, "http_post_url", "");
      c.gsm_apn = get_s(*g, "apn", "");
    }
  }
  if (auto it = j.find("lights"); it != j.end()) {
    c.light_backend = get_s(*it, "backend", c.light_backend);
    c.light_esp32_url = get_s(*it, "esp32_url", "");
    c.light_serial_port = get_s(*it, "serial_port", "");
    c.esp32_token = get_s(*it, "esp32_token", "");
  }
  if (auto it = j.find("dashboard"); it != j.end()) {
    c.host = get_s(*it, "host", c.host);
    c.port = get_i(*it, "port", c.port);
    c.dashboard_token = get_s(*it, "token", "");
  }
  if (c.light_esp32_url.empty()) c.light_esp32_url = c.esp32_url;

  // ---- validation: clamp/warn instead of accepting dangerous nonsense ----
  c.input_size = clampi(c.input_size, 64, 4096, "detector.input_size");
  c.confidence = clampf(c.confidence, 0.05f, 0.95f, "detector.confidence");
  c.nms_iou = clampf(c.nms_iou, 0.05f, 0.95f, "detector.nms_iou");
  c.infer_every_frames = clampi(c.infer_every_frames, 1, 60, "detector.infer_every_frames");
  c.ort_threads = clampi(c.ort_threads, 0, 64, "detector.ort_threads");
  c.min_green_s = clampf(c.min_green_s, 0.5f, 300.f, "signal.min_green_s");
  c.max_green_s = std::max(c.min_green_s, clampf(c.max_green_s, 0.5f, 600.f, "signal.max_green_s"));
  c.yellow_s = clampf(c.yellow_s, 0.5f, 30.f, "signal.yellow_s");
  c.all_red_s = clampf(c.all_red_s, 0.2f, 30.f, "signal.all_red_s");
  c.ped_walk_s = clampf(c.ped_walk_s, 0.f, 120.f, "signal.ped_walk_s");
  c.red_conf = clampf(c.red_conf, 0.05f, 0.98f, "events.red_conf");
  c.accident_conf = clampf(c.accident_conf, 0.05f, 0.98f, "events.accident_conf");
  c.accident_stop_s = clampf(c.accident_stop_s, 0.1f, 30.f, "events.accident_stop_s");
  c.clip_seconds = clampf(c.clip_seconds, 2.f, 30.f, "evidence.clip_seconds");
  c.stop_margin = clampf(c.stop_margin, 0.f, 0.2f, "zones.stop_margin");
  c.inter_x0 = clampf(c.inter_x0, 0.f, 1.f, "zones.inter_x0");
  c.inter_y0 = clampf(c.inter_y0, 0.f, 1.f, "zones.inter_y0");
  c.inter_x1 = clampf(c.inter_x1, 0.f, 1.f, "zones.inter_x1");
  c.inter_y1 = clampf(c.inter_y1, 0.f, 1.f, "zones.inter_y1");
  if (c.inter_x1 <= c.inter_x0 || c.inter_y1 <= c.inter_y0) {
    std::cerr << "[config] WARNING zones rectangle inverted/degenerate - resetting to defaults\n";
    c.inter_x0 = 0.40f; c.inter_y0 = 0.40f; c.inter_x1 = 0.60f; c.inter_y1 = 0.60f;
  }
  c.stop_ns = clampf(c.stop_ns, 0.01f, 0.49f, "zones.stop_ns");
  c.stop_ew = clampf(c.stop_ew, 0.01f, 0.49f, "zones.stop_ew");
  if (!c.dashboard_token.empty() && c.dashboard_token.size() < 16) {
    bool lb = c.host == "127.0.0.1" || c.host == "localhost" || c.host == "::1";
    if (!lb) std::cerr << "[config] WARNING dashboard.token is shorter than 16 chars - use a long random token for non-loopback binds\n";
  }
  if (c.port < 1 || c.port > 65535) {
    std::cerr << "[config] WARNING dashboard.port=" << c.port << " invalid - using 8080\n";
    c.port = 8080;
  }
  bool loopback = c.host == "127.0.0.1" || c.host == "localhost" || c.host == "::1";
  if (!loopback && c.dashboard_token.empty()) {
    std::cerr << "[config] WARNING dashboard.host=" << c.host << " is NOT loopback and no token is set.\n"
              << "[config] WARNING control endpoints will refuse non-loopback clients until dashboard.token is set.\n";
  }
  return c;
}

}  // namespace signaleye
