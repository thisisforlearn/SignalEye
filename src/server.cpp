// SignalEye - Copyright (C) 2026 Vaibhav
// SPDX-License-Identifier: GPL-3.0-or-later
#include "server.hpp"
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <json.hpp>

namespace signaleye {
namespace fs = std::filesystem;

bool constant_time_equals(const std::string& a, const std::string& b) {
  // Hash both sides to fixed length first (audit L-2: no length leak via loop).
  auto fnv = [](const std::string& s, uint64_t seed) {
    uint64_t h = seed;
    for (unsigned char c : s) { h ^= c; h *= 1099511628211ULL; }
    h ^= (uint64_t)s.size() + 0x9e3779b97f4a7c15ULL;
    return h;
  };
  uint64_t ha1 = fnv(a, 1469598103934665603ULL), hb1 = fnv(b, 1469598103934665603ULL);
  uint64_t ha2 = fnv(a, 1099511628211ULL), hb2 = fnv(b, 1099511628211ULL);
  return ha1 == hb1 && ha2 == hb2;
}

dashboard_server::dashboard_server(std::string host, int port, std::string www_dir, std::string evidence_dir, std::string token)
    : host_(std::move(host)), www_dir_(std::move(www_dir)), evidence_dir_(std::move(evidence_dir)),
      token_(std::move(token)), port_(port), svr_(std::make_unique<httplib::Server>()) {}

dashboard_server::~dashboard_server() { stop(); }

bool dashboard_server::is_loopback_bind() const {
  return host_ == "127.0.0.1" || host_ == "localhost" || host_ == "::1";
}

bool dashboard_server::start() {
  std::lock_guard<std::mutex> lk(lifecycle_m_);
  if (th_.joinable()) return listen_state_.load() == 1;  // already started: never assign over joinable thread
  if (!svr_) svr_ = std::make_unique<httplib::Server>();  // restart after stop recreated the server
  stopping_ = false;
  run_done_ = false;
  listen_state_ = 0;
  th_ = std::thread([this] { run(); });
  for (int i = 0; i < 40 && listen_state_.load() == 0; i++)
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
  return listen_state_.load() == 1;
}

void dashboard_server::stop() {
  std::lock_guard<std::mutex> lk(lifecycle_m_);
  stopping_ = true;
  { std::lock_guard<std::mutex> lk2(m_); }
  cv_.notify_all();
  // Retry stop until the run thread actually exits (audit slice12 H2 +
  // slice18 M1): svr_->stop() is a no-op before httplib is running, so a
  // single call can miss a late-binding thread and join would hang forever.
  auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
  while (!run_done_.load() && std::chrono::steady_clock::now() < deadline) {
    if (svr_) svr_->stop();
    if (th_.joinable()) {
      // wait briefly for run() to publish done, then re-issue stop
      std::this_thread::sleep_for(std::chrono::milliseconds(25));
    } else break;
    if (!th_.joinable()) break;
  }
  if (th_.joinable()) th_.join();
  svr_.reset();  // join httplib pool threads while m_/cv_ are still alive (audit HIGH-7)
}

void dashboard_server::update(state_snapshot s, std::vector<uint8_t> jpeg) {
  {
    std::lock_guard<std::mutex> lk(m_);
    state_ = std::move(s);
    if (!jpeg.empty()) { latest_jpeg_ = std::move(jpeg); jpeg_version_++; }
  }
  cv_.notify_all();
}

bool dashboard_server::pop_control(std::string& action) {
  std::lock_guard<std::mutex> lk(ctl_m_);
  if (ctl_queue_.empty()) return false;
  action = ctl_queue_.front();
  ctl_queue_.erase(ctl_queue_.begin());
  return true;
}

bool dashboard_server::host_allowed(const httplib::Request& req) const {
  std::string h = req.get_header_value("Host");
  if (h.empty()) return false;
  auto strip_port = [](std::string s) {
    if (!s.empty() && s.front() == '[') { auto c = s.find(']'); return c == std::string::npos ? s : s.substr(0, c + 1); }
    auto c = s.rfind(':');
    return c == std::string::npos ? s : s.substr(0, c);
  };
  std::string bare = strip_port(h);
  for (char& c : bare) c = (char)std::tolower((unsigned char)c);
  if (!bare.empty() && bare.back() == '.') bare.pop_back();  // trailing-dot form
  if (bare.empty()) return false;  // audit L-1: empty host never matches
  if (h.find('@') != std::string::npos) return false;  // userinfo tricks (audit LOW-3)
  if (bare.front() != '[') {
    auto colon = h.rfind(':');
    if (colon != std::string::npos) {
      std::string ps = h.substr(colon + 1);
      if (ps.empty()) return false;
      for (char c : ps) if (c < '0' || c > '9') return false;
    }
  }
  std::string cfg_host = host_;
  for (char& c : cfg_host) c = (char)std::tolower((unsigned char)c);
  if (bare == cfg_host) return true;
  if (bare == "127.0.0.1" || bare == "localhost" || bare == "[::1]" || bare == "::1") return true;
  return false;
}

bool dashboard_server::origin_allowed(const std::string& origin) const {
  // Exact scheme+host(+port) compare (audit M-2): no substring matching.
  auto scheme_end = origin.find("://");
  if (scheme_end == std::string::npos) return false;
  std::string scheme = origin.substr(0, scheme_end);
  if (scheme != "http" && scheme != "https") return false;
  std::string rest = origin.substr(scheme_end + 3);
  auto slash = rest.find('/');
  std::string hp = slash == std::string::npos ? rest : rest.substr(0, slash);
  if (hp.empty() || hp.find('@') != std::string::npos) return false;  // audit LOW-3
  std::string bare;
  if (hp.front() == '[') {
    auto c = hp.find(']');
    if (c == std::string::npos) return false;
    bare = hp.substr(0, c + 1);
  } else {
    auto colon = hp.rfind(':');
    bare = colon == std::string::npos ? hp : hp.substr(0, colon);
  }
  for (char& c : bare) c = (char)std::tolower((unsigned char)c);
  std::string cfg_host = host_;
  for (char& c : cfg_host) c = (char)std::tolower((unsigned char)c);
  return bare == cfg_host || bare == "127.0.0.1" || bare == "localhost" || bare == "[::1]" || bare == "::1";
}

bool dashboard_server::token_ok(const httplib::Request& req, bool allow_query) const {
  bool need = !token_.empty() || !is_loopback_bind();
  if (!need) return true;
  if (token_.empty()) return false;  // non-loopback without token: fail closed
  std::string provided = req.get_header_value("X-Dashboard-Token");
  if (provided.empty()) {
    std::string auth = req.get_header_value("Authorization");
    if (auth.rfind("Bearer ", 0) == 0) provided = auth.substr(7);
  }
  // Query-string tokens only where headers are impossible (<img> stream /
  // evidence). /api/* is header-only (audit M-3: no token in URLs/logs).
  if (provided.empty() && allow_query) provided = req.get_param_value("token");
  return !provided.empty() && constant_time_equals(provided, token_);
}

void dashboard_server::run() {
  httplib::Server& svr = *svr_;
  svr.set_logger([](const httplib::Request&, const httplib::Response&) {});
  svr.set_payload_max_length(64 * 1024);

  svr.set_pre_routing_handler([this](const httplib::Request& req, httplib::Response& res) -> httplib::Server::HandlerResponse {
    using HR = httplib::Server::HandlerResponse;
    if (!host_allowed(req)) { res.status = 403; res.set_content("forbidden host", "text/plain"); return HR::Handled; }
    const std::string& p = req.path;
    bool is_api = p.rfind("/api/", 0) == 0 && p != "/api/health";
    bool is_stream = p == "/stream.mjpg";
    bool is_evidence = p.rfind("/evidence/", 0) == 0;
    bool protected_path = is_api || is_stream || is_evidence;
    if (protected_path && !token_ok(req, is_stream || is_evidence)) {
      std::this_thread::sleep_for(std::chrono::milliseconds(250));  // guessing throttle (audit M-4)
      res.status = 401;
      res.set_content("unauthorized (dashboard token required)", "text/plain");
      return HR::Handled;
    }
    if (p == "/api/control" && req.method == "POST") {
      std::string origin = req.get_header_value("Origin");
      if (!origin.empty() && !origin_allowed(origin)) {
        res.status = 403;
        res.set_content("forbidden origin", "text/plain");
        return HR::Handled;
      }
      std::string ct = req.get_header_value("Content-Type");
      auto semi = ct.find(';');
      std::string media = semi == std::string::npos ? ct : ct.substr(0, semi);
      auto trim = [](std::string s) {
        while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.erase(s.begin());
        while (!s.empty() && (s.back() == ' ' || s.back() == '\t')) s.pop_back();
        return s;
      };
      if (trim(media) != "application/json") {
        res.status = 415;
        res.set_content("application/json required", "text/plain");
        return HR::Handled;
      }
    }
    return HR::Unhandled;
  });

  auto secure = [](httplib::Response& res) {
    res.set_header("X-Content-Type-Options", "nosniff");
    res.set_header("Cache-Control", "no-store");
  };

  svr.Get("/api/health", [](const httplib::Request&, httplib::Response& res) {
    res.set_content("{\"ok\":true,\"service\":\"SignalEye\"}", "application/json");
  });

  svr.Get("/api/state", [this, secure](const httplib::Request&, httplib::Response& res) {
    state_snapshot s;
    { std::lock_guard<std::mutex> lk(m_); s = state_; }
    nlohmann::json j;
    j["phase"] = s.phase; j["ns"] = s.ns; j["ew"] = s.ew;
    j["countdown_s"] = s.countdown_s;
    j["ns_vehicles"] = s.ns_vehicles; j["ew_vehicles"] = s.ew_vehicles;
    j["pedestrians"] = s.pedestrians; j["queue"] = s.queue_total; j["queue_total"] = s.queue_total;
    j["fps"] = s.fps; j["inference_ms"] = s.inference_ms;
    j["mode"] = s.mode; j["camera"] = s.camera; j["detector"] = s.detector_name;
    j["scenario"] = s.scenario; j["uptime_s"] = s.uptime_s;
    j["events_total"] = s.events_total; j["alerts_sent"] = s.alerts_sent;
    j["ped_call_active"] = s.ped_call_active; j["lights_ok"] = s.lights_ok;
    j["detector_degraded"] = s.detector_degraded;
    secure(res);
    res.set_content(j.dump(), "application/json");
  });

  svr.Get("/api/events", [this, secure](const httplib::Request&, httplib::Response& res) {
    std::vector<event_record> ev;
    { std::lock_guard<std::mutex> lk(m_); ev = events_; }
    nlohmann::json arr = nlohmann::json::array();
    for (size_t i = ev.size(); i-- > 0;) {
      const auto& e = ev[i];
      nlohmann::json j;
      j["id"] = e.id; j["time"] = e.time_iso; j["type"] = e.type; j["plate"] = e.plate;
      j["description"] = e.description; j["confidence"] = e.confidence;
      j["image"] = e.image; j["clip"] = e.clip;
      arr.push_back(j);
    }
    secure(res);
    res.set_content(arr.dump(), "application/json");
  });

  svr.Post("/api/control", [this](const httplib::Request& req, httplib::Response& res) {
    std::string action;
    try {
      auto j = nlohmann::json::parse(req.body);
      if (j.is_object() && j.contains("action") && j["action"].is_string()) action = j["action"].get<std::string>();
    } catch (...) {
      res.status = 400;
      res.set_content("{\"ok\":false,\"error\":\"invalid json\"}", "application/json");
      return;
    }
    static const std::set<std::string> kActions = {"auto", "manual_ns", "manual_ew", "all_red",
                                                   "emergency", "pedestrian_call", "scenario_normal",
                                                   "scenario_redlight", "scenario_accident", "scenario_queue"};
    if (!kActions.count(action)) {
      res.status = 400;
      res.set_content("{\"ok\":false,\"error\":\"unknown action\"}", "application/json");
      return;
    }
    {
      std::lock_guard<std::mutex> lk(ctl_m_);
      if (ctl_queue_.size() >= 16) {
        res.status = 503;
        res.set_content("{\"ok\":false,\"error\":\"control queue full\"}", "application/json");
        return;
      }
      ctl_queue_.push_back(action);
    }
    res.set_content("{\"ok\":true}", "application/json");
  });

  svr.Get("/stream.mjpg", [this](const httplib::Request& req, httplib::Response& res) {
    if (req.method == "HEAD") { res.status = 405; return; }  // audit slice12 H1: HEAD never invokes provider
    struct conn_state { unsigned long long last_version = 0; std::atomic<bool> counted{true}; };
    auto st = std::make_shared<conn_state>();  // allocate BEFORE admission (audit slice12 L1)
    auto release = [this, st]() {
      if (st->counted.exchange(false, std::memory_order_acq_rel)) stream_clients_--;
    };
    {  // CAS admission (audit LOW-1): check-then-increment race closed.
      int c = stream_clients_.load();
      bool admitted = false;
      while (!admitted) {
        if (c >= 4) break;
        if (stream_clients_.compare_exchange_weak(c, c + 1)) admitted = true;
      }
      if (!admitted) {
        res.status = 503;
        res.set_content("too many stream viewers", "text/plain");
        return;
      }
    }
    res.set_chunked_content_provider(
        "multipart/x-mixed-replace; boundary=frame",
        [this, st, release](size_t, httplib::DataSink& sink) {
          // Audit HIGH-5: dead socket (tab closed) is detected here via
          // is_writable/write failure and releases the slot exactly once.
          if (!sink.is_writable()) { release(); return false; }
          if (stopping_.load()) { release(); return false; }
          std::vector<uint8_t> jpg;
          {
            std::unique_lock<std::mutex> lk(m_);
            bool fresh = cv_.wait_for(lk, std::chrono::milliseconds(500), [&] {
              return stopping_.load() || jpeg_version_ != st->last_version;
            });
            if (stopping_.load()) { release(); return false; }
            if (!fresh || latest_jpeg_.empty()) return true;  // no new frame yet: wait quietly
            jpg = latest_jpeg_;
            st->last_version = jpeg_version_;
          }
          std::string header = "--frame\r\nContent-Type: image/jpeg\r\nContent-Length: " +
                               std::to_string(jpg.size()) + "\r\n\r\n";
          if (!sink.write(header.data(), header.size()) ||
              !sink.write((const char*)jpg.data(), jpg.size()) ||
              !sink.write("\r\n", 2)) {
            release();
            return false;
          }
          if (stopping_.load()) { release(); return false; }  // audit slice12 H1: never exit unreleased
          return true;
        },
        [release](bool) { release(); });  // httplib releaser: runs on Response destruction (audit slice12 H1)
  });

  svr.Get("/evidence/(.*)", [this, secure](const httplib::Request& req, httplib::Response& res) {
    if (req.matches.size() < 2 || !req.matches[1].matched) { res.status = 404; return; }  // audit slice13 LOW (sub_match::matched is a field in libstdc++)
    std::string name = req.matches[1];
    if (name.find("..") != std::string::npos || name.find('/') != std::string::npos ||
        name.find('\\') != std::string::npos) { res.status = 400; return; }
    std::string ext = fs::path(name).extension().string();
    std::string ct;
    if (ext == ".jpg" || ext == ".jpeg") ct = "image/jpeg";
    else if (ext == ".avi") ct = "video/x-msvideo";
    else { res.status = 404; return; }  // allowlist only (never serve config/secrets)
    std::string path = (fs::path(evidence_dir_) / name).string();
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    if (!in) { res.status = 404; return; }
    auto fsz = in.tellg();
    const std::streamoff kMaxEvidence = 32 * 1024 * 1024;
    if (fsz < 0 || fsz > kMaxEvidence) { res.status = 413; return; }
    in.seekg(0);
    std::string body;
    body.resize((size_t)fsz);
    if (fsz > 0 && !in.read(body.data(), fsz)) { res.status = 500; return; }
    secure(res);
    res.set_content(std::move(body), ct);  // move overload: one copy total (audit slice13 LOW)
  });

  svr.set_mount_point("/", www_dir_.c_str());
  svr.set_error_handler([](const httplib::Request&, httplib::Response& res) {
    if (res.status == 404) res.set_content("SignalEye: not found (dashboard is at /)", "text/plain");
  });

  bool ok = false;
  try {
    if (stopping_.load()) {
      listen_state_ = -1;  // stopped before bind: never enter listen (audit slice12 H2)
    } else if (!svr.bind_to_port(host_.c_str(), port_)) {
      std::cerr << "[dashboard] bind failed on " << host_ << ":" << port_ << " (port in use?)\n";
    } else if (stopping_.load()) {
      listen_state_ = -1;  // stopped during bind: do not enter listen loop
    } else {
      listen_state_ = 1;  // bound and about to serve: start() may proceed
      bool served = svr.listen_after_bind();
      ok = served;
      if (!served && !stopping_.load()) listen_state_ = -1;  // audit LOW: don't report healthy on failed listen
    }
  } catch (const std::exception& e) {
    std::cerr << "[dashboard] listen failed on " << host_ << ":" << port_ << ": " << e.what() << "\n";
    ok = false;
  }
  if (listen_state_.load() == 0) listen_state_ = ok ? 1 : -1;
  else if (!ok && !stopping_.load() && listen_state_.load() == 1) listen_state_ = -1;
  run_done_ = true;
}

}  // namespace signaleye
