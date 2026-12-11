// SignalEye - Copyright (C) 2026 Vaibhav
// SPDX-License-Identifier: GPL-3.0-or-later
#include "lights.hpp"
#include <chrono>
#include <condition_variable>
#include <iostream>
#include <json.hpp>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <httplib.h>
#include "util.hpp"

namespace signaleye {

// ---------- ESP32 HTTP (POST state changes; heartbeat re-sends state) ----------
esp32_light::esp32_light(std::string base_url, std::string token)
    : base_(std::move(base_url)), token_(std::move(token)) {
  auto u = util::parse_http_url(base_);
  base_prefix_ = u.path;
  while (base_prefix_.size() > 1 && base_prefix_.back() == '/') base_prefix_.pop_back();
  if (base_prefix_ == "/") base_prefix_.clear();
}
bool esp32_light::post(const std::string& path) {
  auto u = util::parse_http_url(base_);
  if (!u.ok) { std::cerr << "[lights] esp32 invalid base URL: " << base_ << "\n"; return false; }
  if (u.tls) { std::cerr << "[lights] esp32 https unsupported in this build (use http on LAN)\n"; return false; }
  std::string full = base_prefix_ + path;
  httplib::Client cli(u.host, u.port);
  cli.set_connection_timeout(2, 0);
  cli.set_read_timeout(3, 0);
  httplib::Headers h;
  if (!token_.empty()) h.emplace("X-SignalEye-Token", token_);
  auto res = cli.Post(full, h, "", "text/plain");
  if (!res) return false;
  if (res->status == 503) return false;  // firmware busy - treated as not delivered (retry via heartbeat)
  if (res->status < 200 || res->status >= 300) return false;
  // Require a JSON body explicitly confirming ok:true (audit L4: a captive
  // portal HTML 200 page must not count as delivered).
  try {
    auto j = nlohmann::json::parse(res->body);
    return j.is_object() && j.value("ok", false) == true;
  } catch (...) { return false; }
}
bool esp32_light::set(const std::string& ns, const std::string& ew) {
  bool ok = post("/light?ns=" + ns + "&ew=" + ew + "&hb=1");
  if (ok) { last_ns_ = ns; last_ew_ = ew; }  // record only on confirmed delivery
  return ok;
}
bool esp32_light::heartbeat() {
  if (last_ns_ == "?") return true;
  // Re-send FULL state (not a bare ping): if the firmware watchdog dropped to
  // AUTO during a stall, resume re-syncs to the correct colours instead of
  // sticking all-red until the next phase change.
  return post("/light?ns=" + last_ns_ + "&ew=" + last_ew_ + "&hb=1");
}
bool esp32_light::buzzer(bool on) { return post(std::string("/buzzer?on=") + (on ? "1" : "0")); }
bool esp32_light::buzzer_pattern(float seconds) {
  // Fire-and-forget (audit HIGH-2): the firmware pattern auto-expires at the
  // requested duration; sleeping here would stall queued light changes on
  // the async worker. Duration is passed as ?dur=<ms>.
  int ms = (int)std::clamp(seconds * 1000.f, 200.f, 5000.f);
  return post("/buzzer?pattern=emergency&dur=" + std::to_string(ms));
}

// ---------- serial ----------
bool serial_light::send_line(const std::string& s) {
  if (!sp_.is_open()) {
    if (!sp_.open_port(port_)) {
      if (++fail_streak_ <= 3 || fail_streak_ % 25 == 0)
        std::cerr << "[lights] serial open failed: " << port_ << " (attempt " << fail_streak_ << ")\n";
      return false;
    }
  }
  bool ok = sp_.write_str(s + "\n");
  if (!ok) {
    sp_.close_port();  // reopen next time (unplug/replug recovery)
    if (++fail_streak_ <= 3 || fail_streak_ % 25 == 0)
      std::cerr << "[lights] serial write failed - will reopen\n";
    return false;
  }
  fail_streak_ = 0;
  return true;
}
bool serial_light::set(const std::string& ns, const std::string& ew) {
  bool ok = send_line("NS:" + ns + " EW:" + ew);
  if (ok) { last_ns_ = ns; last_ew_ = ew; }
  return ok;
}
bool serial_light::heartbeat() {
  if (last_ns_ == "?") return true;
  return send_line("HB NS:" + last_ns_ + " EW:" + last_ew_);
}
bool serial_light::buzzer(bool on) { return send_line(on ? "BZ:1" : "BZ:0"); }
bool serial_light::buzzer_pattern(float seconds) {
  // Audit M4: clamp like the ESP32 path (generic serial protocols have no
  // device-side expiry, so the bounded duration + worker-thread sleep here
  // is the contract; documented in lights.hpp).
  float clamped = std::clamp(seconds, 0.2f, 5.f);
  if (!send_line("BZ:1")) return false;
  std::this_thread::sleep_for(std::chrono::milliseconds((int)(clamped * 1000.f)));
  return send_line("BZ:0");
}

// ---------- async wrapper ----------
struct async_light_backend::impl {
  std::mutex m;
  std::condition_variable cv;
  std::string want_ns = "?", want_ew = "?";
  std::string delivered_ns = "?", delivered_ew = "?";  // last CONFIRMED delivery
  bool dirty = false;
  bool hb_due = false;
  bool stop = false;
  float buzz_seconds = 0;  // >0 = pattern requested (consumed by worker)
  bool buzz_on = false;
  bool buzz_pending = false;
  bool buzz_running = false;  // picked up but not yet executed (flush honesty)
  std::thread th;
};

async_light_backend::async_light_backend(std::unique_ptr<light_backend> real)
    : real_(std::move(real)), p_(std::make_shared<impl>()) {
  if (!real_) throw std::invalid_argument("async_light_backend requires a non-null backend");
  auto self = p_;
  p_->th = std::thread([this, self] { worker(self); });
}
async_light_backend::~async_light_backend() {
  {
    std::lock_guard<std::mutex> lk(p_->m);
    p_->stop = true;
  }
  p_->cv.notify_all();
  if (p_->th.joinable()) p_->th.join();
}
const char* async_light_backend::name() const { return real_->name(); }
bool async_light_backend::set(const std::string& ns, const std::string& ew) {
  auto self = p_;  // keep impl alive for this call (audit slice10 M)
  {
    std::lock_guard<std::mutex> lk(self->m);
    self->want_ns = ns; self->want_ew = ew; self->dirty = true;
  }
  self->cv.notify_one();
  return true;
}
bool async_light_backend::heartbeat() {
  auto self = p_;  // keep impl alive for this call (audit slice10 M)
  {
    std::lock_guard<std::mutex> lk(self->m);
    self->hb_due = true;
  }
  self->cv.notify_one();
  return true;
}
bool async_light_backend::buzzer(bool on) {
  auto self = p_;  // keep impl alive for this call (audit slice10 M)
  {
    std::lock_guard<std::mutex> lk(self->m);
    self->buzz_on = on; self->buzz_pending = true; self->buzz_seconds = 0;
  }
  self->cv.notify_one();
  return true;
}
bool async_light_backend::buzzer_pattern(float seconds) {
  auto self = p_;  // keep impl alive for this call (audit slice10 M)
  {
    std::lock_guard<std::mutex> lk(self->m);
    self->buzz_seconds = seconds; self->buzz_pending = true;
  }
  self->cv.notify_one();
  return true;
}
bool async_light_backend::flush(int timeout_ms) {
  auto self = p_;  // keep impl alive for this call (audit slice10 M)
  auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
  std::unique_lock<std::mutex> lk(self->m);
  return self->cv.wait_until(lk, deadline, [&] {
    return self->delivered_ns == self->want_ns && self->delivered_ew == self->want_ew &&
           !self->dirty && !self->buzz_pending && !self->buzz_running;
  });
}

void async_light_backend::worker(std::shared_ptr<impl> sp) {
  int backoff_ms = 250;
  auto last_log = std::chrono::steady_clock::now() - std::chrono::seconds(60);
  while (true) {
    std::string want_ns, want_ew;
    bool do_hb = false, do_buzz = false, buzz_on = false;
    float buzz_secs = 0;
    bool attempted = false;
    bool ok = true;
    {
      std::unique_lock<std::mutex> lk(sp->m);
      sp->cv.wait_for(lk, std::chrono::milliseconds(1000), [&] {
        return sp->stop || sp->dirty || sp->hb_due || sp->buzz_pending;
      });
      if (sp->stop) return;
      want_ns = sp->want_ns; want_ew = sp->want_ew;
      do_hb = sp->hb_due; sp->hb_due = false;
      bool has_state = sp->dirty && want_ns != "?";
      if (has_state) sp->dirty = false;
      do_buzz = sp->buzz_pending;
      buzz_on = sp->buzz_on; buzz_secs = sp->buzz_seconds;
      sp->buzz_pending = false;
      if (do_buzz) sp->buzz_running = true;
      bool need_set = has_state && (want_ns != sp->delivered_ns || want_ew != sp->delivered_ew);
      bool hb_eligible = sp->delivered_ns != "?";  // snapshot under lock (audit slice10 LOW)
      lk.unlock();
      bool set_ok = false;
      if (need_set) {
        attempted = true;
        set_ok = real_->set(want_ns, want_ew);
        ok = set_ok;
      } else if (do_hb && hb_eligible) {
        attempted = true;
        ok = real_->heartbeat();
      }
      if (do_buzz) {
        attempted = true;
        if (buzz_secs > 0) ok = real_->buzzer_pattern(buzz_secs) && ok;
        else ok = real_->buzzer(buzz_on) && ok;
      }
      {  // state updates + notify UNDER one lock hold (audit slice18 L2: no missed flush wakeup)
        std::lock_guard<std::mutex> lkN(sp->m);
        if (set_ok) { sp->delivered_ns = want_ns; sp->delivered_ew = want_ew; }
        if (do_buzz) sp->buzz_running = false;
        sp->cv.notify_all();
      }
    }
    if (!attempted) continue;  // idle timeout: link_ok unchanged (audit LOW)
    link_ok_ = ok;
    if (!ok) {
      auto now = std::chrono::steady_clock::now();
      if (now - last_log > std::chrono::seconds(5)) {
        last_log = now;
        std::cerr << "[lights] delivery failure (" << real_->name() << ") - retrying with backoff; "
                  << "dashboard state may differ from physical lights\n";
      }
      {
        std::lock_guard<std::mutex> lk(sp->m);
        if (sp->delivered_ns != sp->want_ns || sp->delivered_ew != sp->want_ew) sp->dirty = true;
      }
      // Capped backoff before retry (audit HIGH-3: no hot spin on dead serial).
      std::unique_lock<std::mutex> lk(sp->m);
      sp->cv.wait_for(lk, std::chrono::milliseconds(backoff_ms), [&] { return sp->stop; });
      backoff_ms = std::min(backoff_ms * 2, 2000);
    } else {
      backoff_ms = 250;
    }
  }
}
async_light_backend* as_async(light_backend* b) { return dynamic_cast<async_light_backend*>(b); }

// ---------- factory ----------
std::unique_ptr<light_backend> make_light_backend_uptr(const config& cfg) {
  std::unique_ptr<light_backend> real;
  if (cfg.light_backend == "esp32") {
    std::cout << "[lights] backend=esp32-http base=" << cfg.light_esp32_url << "\n";
    real = std::make_unique<esp32_light>(cfg.light_esp32_url, cfg.esp32_token);
  } else if (cfg.light_backend == "serial" && !cfg.light_serial_port.empty()) {
    std::cout << "[lights] backend=serial port=" << cfg.light_serial_port << "\n";
    real = std::make_unique<serial_light>(cfg.light_serial_port);
  } else {
    std::cout << "[lights] backend=virtual (dashboard/log only)\n";
    real = std::make_unique<virtual_light>();
  }
  return std::make_unique<async_light_backend>(std::move(real));
}

}  // namespace signaleye
