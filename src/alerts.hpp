// SignalEye - Copyright (C) 2026 Vaibhav
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <queue>
#include <string>
#include <thread>
#include <vector>
#include "config.hpp"
#include "engine.hpp"

namespace signaleye {

// All channels are optional and config-driven; a channel with no destination
// configured is silently skipped. Dispatch runs on its own thread so the
// pipeline never blocks on the network/modem. No secrets in code or git.
// https:// URLs FAIL CLOSED in this build (no TLS downgrade): use an http://
// relay on a trusted LAN, or terminate TLS at a local reverse proxy.
class alert_dispatcher {
 public:
  explicit alert_dispatcher(const config& cfg);
  ~alert_dispatcher();
  void dispatch(const event_record& ev);
  // Wait until the queue is empty and no job is in flight (or timeout).
  bool flush(int timeout_ms = 5000);
  int sent_count() const { return sent_count_.load(); }
  int dropped_count() const { return dropped_count_.load(); }
  bool any_channel_configured() const;

 private:
  struct job { event_record ev; };
  void worker();
  bool send_webhook(const job& j, const std::vector<uint8_t>& img, const std::vector<uint8_t>& clip);
  bool send_email_api(const job& j, const std::vector<uint8_t>& img);
  bool send_gsm(const job& j, const std::vector<uint8_t>& img);
  const config cfg_;  // by value: worker thread reads it (audit slice8 LOW latent UAF if owner dies first)
  std::thread th_;
  std::mutex m_;
  std::condition_variable cv_;
  std::queue<job> q_;
  std::atomic<bool> stop_{false};
  std::atomic<int> sent_count_{0};
  std::atomic<int> dropped_count_{0};
  std::atomic<bool> in_flight_{false};
  std::atomic<long long> stop_deadline_ms_{0};  // shutdown drain bound (audit L4)
};

// Cross-platform serial (Windows COMx / Linux tty), 115200 8N1, with
// write-retry on partial/EAGAIN writes and checked port setup.
class serial_port {
 public:
  serial_port() = default;
  ~serial_port();
  serial_port(const serial_port&) = delete;
  serial_port& operator=(const serial_port&) = delete;
  bool open_port(const std::string& name);
  void close_port();
  bool is_open() const;
  bool write_str(const std::string& s);
  bool write_bytes(const uint8_t* d, size_t n);
  std::string read_until(const std::vector<std::string>& tokens, int timeout_ms);
  std::string read_for(int ms);

 private:
  void* handle_ = nullptr;  // HANDLE on Windows, unused on Linux
  int fd_ = -1;             // Linux fd
};

std::string base64_encode(const std::vector<uint8_t>& data);
std::vector<uint8_t> read_file_bytes(const std::string& path);
// Stat-first capped read: files over cap are rejected WITHOUT allocating
// (audit M7) - returns empty when missing/oversized.
std::vector<uint8_t> read_file_bytes_capped(const std::string& path, size_t cap);

}  // namespace signaleye
