// SignalEye - Copyright (C) 2026 Vaibhav
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <atomic>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include <httplib.h>
#include "engine.hpp"
#include "signal.hpp"

namespace signaleye {

struct state_snapshot {
  std::string phase = "ALL_RED_TO_NS", ns = "R", ew = "R", mode = "AI";
  std::string camera = "SIM", detector_name = "simulated", scenario = "normal";
  float countdown_s = 0, fps = 0, inference_ms = 0;
  int ns_vehicles = 0, ew_vehicles = 0, pedestrians = 0, queue_total = 0;
  int events_total = 0, alerts_sent = 0;
  double uptime_s = 0;
  bool ped_call_active = false;
  bool lights_ok = true;
  bool detector_degraded = false;
};

// Dashboard HTTP server. Security: Host-header allowlist always (DNS-rebinding
// guard), token required on API/stream/evidence when a token is configured OR
// when bound non-loopback (fail closed), Origin + JSON Content-Type enforced
// on POST /api/control, payload capped, evidence extension-allowlisted.
class dashboard_server {
 public:
  dashboard_server(std::string host, int port, std::string www_dir, std::string evidence_dir, std::string token);
  ~dashboard_server();
  bool start();
  void stop();
  void update(state_snapshot s, std::vector<uint8_t> annotated_jpeg);
  void set_events(const std::vector<event_record>& ev) { std::lock_guard<std::mutex> lk(m_); events_ = ev; }
  bool pop_control(std::string& action);
  bool running() const { return listen_state_.load() == 1; }
  int stream_subscribers() const { return stream_clients_.load(); }

 private:
  void run();
  bool host_allowed(const httplib::Request& req) const;
  bool token_ok(const httplib::Request& req, bool allow_query) const;
  bool origin_allowed(const std::string& origin) const;
  bool is_loopback_bind() const;
  std::string host_, www_dir_, evidence_dir_, token_;
  int port_;
  std::thread th_;
  std::atomic<int> listen_state_{0};  // 0 pending, 1 ok, -1 failed
  std::atomic<bool> stopping_{false};
  std::atomic<bool> run_done_{false};
  std::mutex lifecycle_m_;  // serializes start/stop transitions (audit slice12 M1)
  std::atomic<int> stream_clients_{0};
  std::mutex m_;
  std::condition_variable cv_;
  state_snapshot state_;
  std::vector<uint8_t> latest_jpeg_;
  std::vector<event_record> events_;
  unsigned long long jpeg_version_ = 0;
  std::mutex ctl_m_;
  std::vector<std::string> ctl_queue_;
  // svr_ declared LAST so it is destroyed FIRST (its worker threads join
  // while m_/cv_/state_ are still alive - audit HIGH-7).
  std::unique_ptr<httplib::Server> svr_;
};

bool constant_time_equals(const std::string& a, const std::string& b);

}  // namespace signaleye
