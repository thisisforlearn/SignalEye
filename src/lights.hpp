// SignalEye - Copyright (C) 2026 Vaibhav
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <atomic>
#include <memory>
#include <string>
#include "alerts.hpp"
#include "config.hpp"

namespace signaleye {

// Physical light driver interface. set() is called on every desired change;
// heartbeat() ~1/s re-sends the FULL desired state (so a far-end watchdog
// resume re-syncs instead of sticking all-red).
class light_backend {
 public:
  virtual ~light_backend() = default;
  virtual bool set(const std::string& ns, const std::string& ew) = 0;
  virtual bool heartbeat() { return true; }
  virtual bool buzzer(bool on) { (void)on; return true; }
  virtual bool buzzer_pattern(float seconds) { (void)seconds; return true; }
  virtual const char* name() const = 0;
};

class virtual_light : public light_backend {
 public:
  bool set(const std::string& ns, const std::string& ew) override { last_ns_ = ns; last_ew_ = ew; return true; }
  const char* name() const override { return "virtual"; }
  std::string last_ns() const { return last_ns_; }
  std::string last_ew() const { return last_ew_; }
 private:
  std::string last_ns_ = "R", last_ew_ = "R";
};

class esp32_light : public light_backend {
 public:
  esp32_light(std::string base_url, std::string token);  // defined in .cpp (URL prefix parse)
  bool set(const std::string& ns, const std::string& ew) override;
  bool heartbeat() override;
  bool buzzer(bool on) override;
  bool buzzer_pattern(float seconds) override;
  const char* name() const override { return "esp32-http"; }
 private:
  bool post(const std::string& path);
  std::string base_, token_, base_prefix_;
  std::string last_ns_ = "?", last_ew_ = "?";
};

class serial_light : public light_backend {
 public:
  explicit serial_light(std::string port) : port_(std::move(port)) {}
  bool set(const std::string& ns, const std::string& ew) override;
  bool heartbeat() override;
  bool buzzer(bool on) override;
  bool buzzer_pattern(float seconds) override;
  const char* name() const override { return "serial"; }
 private:
  bool send_line(const std::string& s);
  std::string port_;
  serial_port sp_;
  int fail_streak_ = 0;
  std::string last_ns_ = "?", last_ew_ = "?";
};

// Async wrapper: owns the real backend on a worker thread with a coalescing
// latest-state slot. set/heartbeat/buzzer_pattern never block the pipeline
// (a dead ESP32 costs timeouts on the WORKER, not the control loop), and the
// worker is joined before the backend is destroyed (no lifetime races).
class async_light_backend : public light_backend {
 public:
  explicit async_light_backend(std::unique_ptr<light_backend> real);
  ~async_light_backend() override;
  bool set(const std::string& ns, const std::string& ew) override;
  bool heartbeat() override;
  bool buzzer(bool on) override;
  bool buzzer_pattern(float seconds) override;
  // Block until the last desired state is delivered (or timeout). Call before
  // shutdown so the final all-red actually reaches the lights (audit HIGH-4).
  bool flush(int timeout_ms = 3000);
  const char* name() const override;
  bool link_ok() const { return link_ok_.load(); }
 private:
  struct impl;
  void worker(std::shared_ptr<impl> sp);
  std::unique_ptr<light_backend> real_;
  // worker thread, condition variable etc. are defined in the .cpp via pimpl
  std::shared_ptr<impl> p_;  // shared: in-flight callers keep impl alive (audit slice10 M)
  std::atomic<bool> link_ok_{false};  // false until first confirmed delivery
};

std::unique_ptr<light_backend> make_light_backend_uptr(const config& cfg);
async_light_backend* as_async(light_backend* b);

}  // namespace signaleye
