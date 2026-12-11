// SignalEye - Copyright (C) 2026 Vaibhav
// SPDX-License-Identifier: GPL-3.0-or-later
#include "engine.hpp"
#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include "tracker.hpp"
#include "util.hpp"
#if SIGNALEYE_HAS_ONNX
#include <onnxruntime_cxx_api.h>
#endif

namespace signaleye {
namespace fs = std::filesystem;

bool validate_indian_plate(std::string& plate) {
  std::string p;
  for (char c : plate) {
    c = (char)std::toupper((unsigned char)c);
    if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')) p += c;
  }
  if (p.size() < 8 || p.size() > 10) return false;
  auto isd = [](char c) { return c >= '0' && c <= '9'; };
  auto isl = [](char c) { return c >= 'A' && c <= 'Z'; };
  auto fix_digit = [](char c) -> char {
    switch (c) { case 'O': return '0'; case 'I': return '1'; case 'S': return '5'; case 'B': return '8'; default: return c; }
  };
  auto fix_letter = [](char c) -> char {
    switch (c) { case '0': return 'O'; case '1': return 'I'; case '5': return 'S'; case '8': return 'B'; default: return c; }
  };
  // last 4 must be digits
  for (size_t i = p.size() - 4; i < p.size(); i++) {
    p[i] = fix_digit(p[i]);
    if (!isd(p[i])) return false;
  }
  // first 2 letters, next 2 digits
  p[0] = fix_letter(p[0]); p[1] = fix_letter(p[1]);
  if (!isl(p[0]) || !isl(p[1])) return false;
  p[2] = fix_digit(p[2]); p[3] = fix_digit(p[3]);
  if (!isd(p[2]) || !isd(p[3])) return false;
  // middle (series): 0 chars (8-char plates) or 1-2 LETTERS (9-10 char plates)
  size_t mid_len = p.size() - 8;
  for (size_t i = 0; i < mid_len; i++) {
    char c = fix_letter(p[4 + i]);
    if (!isl(c)) return false;
    p[4 + i] = c;
  }
  plate = p;
  return true;
}

static std::string iso_now() {
  std::time_t t = std::time(nullptr);
  std::tm tmv{};
#if defined(_WIN32)
  localtime_s(&tmv, &t);
#else
  localtime_r(&t, &tmv);
#endif
  char buf[32];
  std::strftime(buf, sizeof(buf), "%Y-%m-%dT%H:%M:%S", &tmv);
  return buf;
}
static std::string evt_name(int id, const char* ext) {
  char buf[64];
  snprintf(buf, sizeof(buf), "evt_%04d.%s", id, ext);
  return buf;
}

// ---------- plate OCR (optional, recognition-only ONNX, owned per-engine) ----------
struct engine::plate_impl {
  bool loaded = false;
#if SIGNALEYE_HAS_ONNX
  std::unique_ptr<Ort::Env> env;
  std::unique_ptr<Ort::Session> sess;
  std::unique_ptr<Ort::MemoryInfo> mem;
  std::string in_name;
  int in_c = 3, in_h = 48, in_w = 320;
  bool tried = false;
#endif
  std::string charset;  // symbols in model order (CTC blank excluded)
};

engine::engine(const config& cfg) : cfg_(cfg), plate_(std::make_unique<plate_impl>()) {
  std::error_code ec;
  fs::create_directories(cfg_.evidence_dir, ec);
  // Seed event IDs past any existing evidence so prior incidents are never overwritten.
  int mx = 0;
  for (auto& e : fs::directory_iterator(cfg_.evidence_dir, ec)) {
    std::string fn = e.path().filename().string();
    if (fn.rfind("evt_", 0) == 0) {
      char* endp = nullptr;
      long long v = std::strtoll(fn.c_str() + 4, &endp, 10);  // audit: atoi overflow UB avoided
      if (endp && endp != fn.c_str() + 4 && v > mx && v < INT_MAX) mx = (int)v;
    }
  }
  next_id_ = mx + 1;
  // Concurrent-instance guard (warn-only): a stale lock file from a previous
  // run is overwritten; a live peer is reported loudly (IDs could collide).
  {
    auto lock_path = fs::path(cfg_.evidence_dir) / ".signaleye.lock";
    std::error_code lec;
    if (fs::exists(lock_path, lec)) {
      std::cerr << "[engine] WARNING: another SignalEye instance may be running (evidence lock exists) - event IDs may collide\n";
    }
    std::ofstream lf(lock_path, std::ios::trunc);
    lf << "pid-seed=" << next_id_ << "\n";
  }
  std::ifstream cs(cfg_.plate_charset);
  if (cs) { std::getline(cs, plate_->charset); }
  else plate_->charset = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ";
#if SIGNALEYE_HAS_ONNX
  plate_->loaded = fs::exists(cfg_.plate_model);
#endif
}
engine::~engine() = default;

void engine::push_frame(const std::vector<uint8_t>& jpeg, double now_s) {
  if (jpeg.empty()) return;
  ring_.push_back({now_s, jpeg});
  double keep = std::max(2.0, (double)cfg_.clip_seconds);
  while (!ring_.empty() && now_s - ring_.front().first > keep) ring_.pop_front();
  for (auto& pc : pending_) if (pc.frames.size() < 400) { pc.frames.push_back(jpeg); pc.times.push_back(now_s); }
}

event_record engine::make_event(const std::string& type, const std::string& desc, float conf,
                                const frame& img, const std::vector<const track*>& highlight, double now_s) {
  event_record ev;
  ev.id = next_id_++;
  ev.time_iso = iso_now();
  ev.type = type;
  ev.description = desc;
  ev.confidence = conf;
  frame_w_ = img.width; frame_h_ = img.height;
  frame ann = img;
  for (auto* t : highlight) {
    util::draw_rect(ann, (int)t->det.x0, (int)t->det.y0, (int)t->det.x1, (int)t->det.y1, 255, 40, 40, 3);
    std::string lab = type + " #" + std::to_string(t->id);
    util::draw_text(ann, std::max(0, (int)t->det.x0), std::max(0, (int)t->det.y0 - 14), lab, 255, 60, 60, 2);
  }
  std::string fname = evt_name(ev.id, "jpg");
  std::string path = (fs::path(cfg_.evidence_dir) / fname).string();
  auto jpg = util::encode_jpeg(ann, 82);
  if (!jpg.empty()) {
    std::ofstream o(path, std::ios::binary);
    o.write((const char*)jpg.data(), (std::streamsize)jpg.size());
    o.close();
    if (o) ev.image = cfg_.evidence_dir + "/" + fname;
  }
  if (type != "PEDESTRIAN") {
    pending_clip pc;
    pc.event_id = ev.id;
    pc.deadline_s = now_s + 2.0;
    pc.w = img.width; pc.h = img.height;
    double pre_from = now_s - std::max(0.5, (double)cfg_.clip_seconds - 2.0);
    for (auto& fr : ring_) if (fr.first >= pre_from) { pc.frames.push_back(fr.second); pc.times.push_back(fr.first); }
    pending_.push_back(std::move(pc));
  }
  events_.push_back(ev);
  revision_++;
  const size_t kMaxEvents = 500;
  if (events_.size() > kMaxEvents) events_.erase(events_.begin(), events_.begin() + (events_.size() - kMaxEvents));
  return ev;
}

void engine::finish_pending_clips(double now_s, bool force) {
  for (size_t i = 0; i < pending_.size();) {
    if (!force && now_s < pending_[i].deadline_s) { i++; continue; }
    auto pc = std::move(pending_[i]);
    pending_.erase(pending_.begin() + (long)i);
    int fps = 12;
    if (pc.times.size() >= 2 && pc.times.back() > pc.times.front()) {
      double measured = (double)(pc.times.size() - 1) / (pc.times.back() - pc.times.front());
      fps = (int)std::clamp(std::lround(measured), 1L, 30L);
    }
    std::string fname = evt_name(pc.event_id, "avi");
    std::string path = (fs::path(cfg_.evidence_dir) / fname).string();
    bool wrote = util::write_avi_mjpg(path, pc.frames, pc.w, pc.h, fps);
    // Always enqueue for alert dispatch (audit MEDIUM-2): a failed/missing
    // clip degrades to JPEG-only, never to a silently dropped alert.
    event_record done;
    bool found = false;
    for (auto& ev : events_) {
      if (ev.id == pc.event_id) {
        if (wrote) ev.clip = cfg_.evidence_dir + "/" + fname;
        done = ev;
        found = true;
      }
    }
    if (!found) {
      done.id = pc.event_id;
      done.type = "UNKNOWN";
      done.description = "evidence clip finished after event eviction";
      if (wrote) done.clip = cfg_.evidence_dir + "/" + fname;
    }
    if (wrote) revision_++;
    clip_ready_.push_back(done);
  }
}
void engine::tick_idle(double now_s) { finish_pending_clips(now_s, false); }
void engine::finish_all_clips(double now_s) { finish_pending_clips(now_s, true); }
std::vector<event_record> engine::take_clip_ready() {
  std::vector<event_record> out;
  out.swap(clip_ready_);
  return out;
}

std::string engine::read_plate(const track& t, const frame& img) {
  if (!plate_->loaded || img.empty()) return "";
#if SIGNALEYE_HAS_ONNX
  // Crop lower-rear 45% of the vehicle box. Clamp in FLOAT first: casting
  // NaN/Inf/huge floats to int is UB (audit slice4 L).
  if (!std::isfinite(t.det.x0) || !std::isfinite(t.det.y0) || !std::isfinite(t.det.x1) || !std::isfinite(t.det.y1)) return "";
  int x0 = (int)std::clamp(t.det.x0, 0.f, (float)img.width);
  int x1 = (int)std::clamp(t.det.x1, 0.f, (float)img.width);
  int y0 = (int)std::clamp(t.det.y0 + t.det.h() * 0.55f, 0.f, (float)img.height);
  int y1 = (int)std::clamp(t.det.y1, 0.f, (float)img.height);
  if (x1 - x0 < 24 || y1 - y0 < 8) return "";
  if (!plate_->tried) {
    plate_->tried = true;
    try {
      plate_->env = std::make_unique<Ort::Env>(ORT_LOGGING_LEVEL_WARNING, "signaleye-plate");
      Ort::SessionOptions opts; opts.SetIntraOpNumThreads(1);
      std::ifstream mf(cfg_.plate_model, std::ios::binary);
      if (!mf) throw std::runtime_error("cannot open plate model");
      std::vector<char> mb((std::istreambuf_iterator<char>(mf)), std::istreambuf_iterator<char>());
      plate_->sess = std::make_unique<Ort::Session>(*plate_->env, mb.data(), mb.size(), opts);
      plate_->mem = std::make_unique<Ort::MemoryInfo>(Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeCPU));
      auto nm = plate_->sess->GetInputNameAllocated(0, Ort::AllocatorWithDefaultOptions());
      plate_->in_name = nm.get() ? nm.get() : "x";
      auto sh = plate_->sess->GetInputTypeInfo(0).GetTensorTypeAndShapeInfo().GetShape();
      if (sh.size() == 4) {
        if (sh[1] > 0) plate_->in_c = (int)sh[1];
        if (sh[2] > 0) plate_->in_h = (int)sh[2];
        if (sh[3] > 0) plate_->in_w = (int)sh[3];
      }
      if (plate_->in_h < 8 || plate_->in_h > 1024 || plate_->in_w < 16 || plate_->in_w > 2048) {
        std::cerr << "[plate] implausible OCR input dims - disabling OCR\n";
        plate_->loaded = false;
        return "";  // audit L6: never allocate a giant tensor from a corrupt model
      }
      if (plate_->in_c != 1 && plate_->in_c != 3) { plate_->loaded = false; return ""; }
    } catch (const std::exception& e) {
      std::cerr << "[plate] OCR model load failed (" << e.what() << ") - crops only\n";
      plate_->loaded = false;
      return "";
    }
  }
  if (!plate_->sess) return "";
  int cw = x1 - x0, chh = y1 - y0;
  try {
    std::vector<float> tensor((size_t)plate_->in_c * plate_->in_h * plate_->in_w);  // inside try (audit slice4 L)
    for (int y = 0; y < plate_->in_h; y++) {
      int sy = y0 + (int)std::min<int64_t>(chh - 1, (int64_t)y * chh / std::max(1, plate_->in_h));
      for (int x = 0; x < plate_->in_w; x++) {
        int sx = x0 + (int)std::min<int64_t>(cw - 1, (int64_t)x * cw / std::max(1, plate_->in_w));
      const uint8_t* p = &img.rgb[((size_t)sy * img.width + sx) * 3];
      float v = (0.299f * p[0] + 0.587f * p[1] + 0.114f * p[2]) / 255.f;
      v = v * 2.f - 1.f;
      size_t idx = (size_t)y * plate_->in_w + x;
      for (int c = 0; c < plate_->in_c; c++) tensor[(size_t)c * plate_->in_h * plate_->in_w + idx] = v;
    }
  }
    std::array<int64_t, 4> dims{1, plate_->in_c, plate_->in_h, plate_->in_w};
    Ort::Value input = Ort::Value::CreateTensor<float>(*plate_->mem, tensor.data(), tensor.size(), dims.data(), 4);
    const char* ins[]{plate_->in_name.c_str()};
    auto results = plate_->sess->Run(Ort::RunOptions{nullptr}, ins, &input, 1, nullptr, 0);
    if (results.empty()) return "";
    auto info = results[0].GetTensorTypeAndShapeInfo();
    if (info.GetElementType() != ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT) {
      std::cerr << "[plate] OCR output not float32 - disabling OCR\n";
      plate_->loaded = false;
      return "";
    }
    auto osh = info.GetShape();
    if (osh.size() < 2) return "";
    // Validate dims as int64 BEFORE narrowing, and against the real element
    // count (audit slice4 M): never index a tensor by unchecked shape values.
    int64_t dT = osh[osh.size() - 2], dC = osh[osh.size() - 1];
    if (dT < 1 || dC < 2 || dT > INT_MAX || dC > INT_MAX) return "";
    __int128 numel = (__int128)dT * dC;
    for (size_t i = 0; i + 2 < osh.size(); i++) {
      if (osh[i] <= 0) return "";
      numel *= osh[i];
      if (numel > (__int128)info.GetElementCount()) return "";
    }
    if (numel != (__int128)info.GetElementCount()) return "";
    int T = (int)dT, C = (int)dC;
    const float* data = results[0].GetTensorData<float>();
    if (!data) return "";
    std::string raw;
    int prev = -1;
    for (int ti = 0; ti < T; ti++) {
      int best = 0; float bv = data[(size_t)ti * C];
      for (int c = 1; c < C; c++) { float v = data[(size_t)ti * C + c]; if (v > bv) { bv = v; best = c; } }
      if (best != prev && best > 0 && best - 1 < (int)plate_->charset.size()) raw += plate_->charset[best - 1];
      prev = best;
    }
    std::string fixed = raw;
    return validate_indian_plate(fixed) ? fixed : std::string();
  } catch (const std::exception& e) {
    // Audit HIGH-6: an optional OCR failure must never kill signal control.
    std::cerr << "[plate] OCR inference failed (" << e.what() << ") - disabling OCR\n";
    plate_->loaded = false;
    return "";
  }
#else
  (void)t; (void)img;
  return "";
#endif
}

static float front_of(const detection& b, const std::string& appr, int w, int h) {
  if (appr == "NS_N") return b.y1 / (float)std::max(1, h);
  if (appr == "NS_S") return b.y0 / (float)std::max(1, h);
  if (appr == "EW_W") return b.x1 / (float)std::max(1, w);
  if (appr == "EW_E") return b.x0 / (float)std::max(1, w);
  return b.cy() / (float)std::max(1, h);
}
static float eff_line(const std::string& appr, const config& cfg) {
  if (appr == "NS_N") return 0.5f - cfg.stop_ns + cfg.stop_margin;
  if (appr == "NS_S") return 0.5f + cfg.stop_ns - cfg.stop_margin;
  if (appr == "EW_W") return 0.5f - cfg.stop_ew + cfg.stop_margin;
  return 0.5f + cfg.stop_ew - cfg.stop_margin;
}
static bool before_line(float front, float line, const std::string& appr) {
  return (appr == "NS_N" || appr == "EW_W") ? front < line : front > line;
}
static bool crossed_line(float prev_f, float new_f, float line, const std::string& appr) {
  if (appr == "NS_N" || appr == "EW_W") return prev_f < line && new_f >= line;
  return prev_f > line && new_f <= line;
}
static float forward_disp(const track& t, const detection& prev, const std::string& appr, int w, int h) {
  float dx = (t.det.cx() - prev.cx()) / (float)std::max(1, w);
  float dy = (t.det.cy() - prev.cy()) / (float)std::max(1, h);
  if (appr == "NS_N") return dy;
  if (appr == "NS_S") return -dy;
  if (appr == "EW_W") return dx;
  if (appr == "EW_E") return -dx;
  return 0;
}

std::vector<event_record> engine::tick(const frame& img, const std::vector<track>& tracks,
                                       const signal_controller& sig, double now_s, float dt_infer_s) {
  (void)dt_infer_s;
  finish_pending_clips(now_s, false);
  std::vector<event_record> fired;
  std::string ns_c = sig.ns_color(), ew_c = sig.ew_color();

  // Retained-track set: tracker still holds these (missed <= max). Red-light
  // candidates/red credit survive detector flicker for retained tracks and
  // only expire on absence or timeout (audit CRITICAL-1).
  std::set<int> alive;
  for (auto& t : tracks) alive.insert(t.id);
  auto erase_dead = [&](auto& m) {
    for (auto it = m.begin(); it != m.end();)
      if (!alive.count(it->first)) it = m.erase(it); else ++it;
  };
  erase_dead(prev_box_); erase_dead(red_since_);
  erase_dead(last_moving_); erase_dead(pedestrian_confirm_);
  erase_dead(plate_votes_); erase_dead(last_plate_try_);
  for (auto it = red_cand_.begin(); it != red_cand_.end();) {
    if (!alive.count(it->first) || now_s - it->second.t > 3.0) it = red_cand_.erase(it);
    else ++it;
  }
  for (auto it = redlight_fired_tracks_.begin(); it != redlight_fired_tracks_.end();)
    if (!alive.count(*it)) it = redlight_fired_tracks_.erase(it); else ++it;
  for (auto it = pedestrian_fired_tracks_.begin(); it != pedestrian_fired_tracks_.end();)
    if (!alive.count(*it)) it = pedestrian_fired_tracks_.erase(it); else ++it;
  for (auto it = accident_confirm_.begin(); it != accident_confirm_.end();)
    if (!alive.count(it->first.first) || !alive.count(it->first.second)) it = accident_confirm_.erase(it); else ++it;

  // motion evidence for accident rule
  for (auto& t : tracks) {
    if (t.missed == 0 && is_vehicle(t.det.class_id) && t.speed > 15.f) last_moving_[t.id] = now_s;
  }

  // ---- plate reads (throttled; argmax vote) ----
  std::map<int, std::string> track_plate;
  for (auto& t : tracks) {
    if (!plate_->loaded) break;
    if (t.missed > 0) continue;  // audit LOW: skip, never stop trying other tracks
    if (!is_vehicle(t.det.class_id)) continue;
    if (now_s - last_plate_try_[t.id] < 0.5) continue;
    if (t.speed > 30.f && t.seen_count < 6) continue;
    last_plate_try_[t.id] = now_s;
    std::string r = read_plate(t, img);
    if (!r.empty()) {
      auto& votes = plate_votes_[t.id];
      votes.push_back(r);
      if (votes.size() > 20) votes.erase(votes.begin(), votes.begin() + (votes.size() - 20));  // audit L7 cap
      std::map<std::string, int> cnt;
      for (auto& v : votes) cnt[v]++;
      std::string best; int bestn = 0;
      for (auto& kv : cnt) if (kv.second > bestn) { bestn = kv.second; best = kv.first; }
      if (bestn >= 3) track_plate[t.id] = best;
    }
  }

  // ---- red-light: evaluate crossings with red credit from PRIOR ticks ----
  // Crossing creates a candidate (survives missed/jitter ticks for retained
  // tracks); the next LIVE sighting beyond the line with cumulative forward
  // motion since the crossing confirms it (audit CRITICAL-1).
  for (auto& t : tracks) {
    if (!is_vehicle(t.det.class_id) || t.approach.empty()) continue;
    if (t.missed > 0) continue;  // flicker tick: candidate/red credit retained, no evaluation
    std::string appr = t.approach;
    std::string my_color = is_ns_approach(appr) ? ns_c : ew_c;
    float line = eff_line(appr, cfg_);
    float front = front_of(t.det, appr, img.width, img.height);
    auto itp = prev_box_.find(t.id);
    // candidate confirmation (next live sightings; RETAINED on insufficient
    // evidence until confirm / 3s expiry / clear regression - audit H1)
    auto itc = red_cand_.find(t.id);
    if (itc != red_cand_.end()) {
      const std::string& capp = itc->second.appr;  // crossing-time approach (audit L2)
      float cline = eff_line(capp, cfg_);
      float cfront = front_of(t.det, capp, img.width, img.height);
      bool beyond = !before_line(cfront, cline, capp);
      bool regressed = before_line(cfront, cline, capp) &&
                        std::fabs(cfront - cline) > 0.005f;
      detection ref;
      ref.x0 = ref.x1 = itc->second.cx * (float)img.width;
      ref.y0 = ref.y1 = itc->second.cy * (float)img.height;
      float fwd = forward_disp(t, ref, capp, img.width, img.height);
      bool confirmed = beyond && fwd > 0.01f && t.det.confidence >= cfg_.red_conf &&
                         !redlight_fired_tracks_.count(t.id);
      if (confirmed) {
        char buf[256];
        snprintf(buf, sizeof(buf), "Red-light violation: vehicle #%d crossed the stop line on %s approach while signal was RED",
                 t.id, capp.c_str());
        std::string plate = track_plate.count(t.id) ? track_plate[t.id] : "";
        if (plate.empty() && plate_votes_.count(t.id) && !plate_votes_[t.id].empty()) plate = plate_votes_[t.id].back();
        auto ev = make_event("RED_LIGHT", buf, t.det.confidence, img, {&t}, now_s);
        ev.plate = plate;
        for (auto& e : events_) if (e.id == ev.id) e.plate = plate;
        fired.push_back(ev);
        redlight_fired_tracks_.insert(t.id);
        red_cand_.erase(itc);
      } else if (regressed || redlight_fired_tracks_.count(t.id)) {
        red_cand_.erase(itc);  // backed off, or already fired: resolve
      }
      // else: insufficient evidence this sighting (slow creep / conf dip /
      // jitter) - RETAIN candidate for the next live sighting (3s expiry in
      // the erase-dead pass above).
      continue;
    }
    if (t.seen_count < 3 || t.det.confidence < cfg_.red_conf) continue;
    if (redlight_fired_tracks_.count(t.id)) continue;
    if (itp == prev_box_.end()) continue;
    float prev_front = front_of(itp->second, appr, img.width, img.height);
    double red_for = red_since_.count(t.id) ? (now_s - red_since_[t.id]) : 0.0;
    static const bool dbg = std::getenv("SIGNALEYE_DEBUG_RED") != nullptr;
    if (dbg)
      std::cerr << "[dbg-red] t=" << now_s << " id=" << t.id << " appr=" << appr << " color=" << my_color
                << " front=" << front << " line=" << line << " red_for=" << red_for
                << " speed_px_s=" << t.speed << " conf=" << t.det.confidence << "\n";
    if (crossed_line(prev_front, front, line, appr) && my_color == "R" && red_for >= 0.8 && t.speed > 5.f) {
      red_cand_[t.id] = {now_s, (float)t.det.cx() / std::max(1, img.width),
                         (float)t.det.cy() / std::max(1, img.height), appr};
    }
  }
  // maintain red-approach credit for every live vehicle track, every tick
  for (auto& t : tracks) {
    if (t.missed > 0 || !is_vehicle(t.det.class_id) || t.approach.empty()) continue;
    std::string my_color = is_ns_approach(t.approach) ? ns_c : ew_c;
    float line = eff_line(t.approach, cfg_);
    bool before = before_line(front_of(t.det, t.approach, img.width, img.height), line, t.approach);
    if (my_color == "R" && before) {
      if (!red_since_.count(t.id)) red_since_[t.id] = now_s;
    } else {
      red_since_.erase(t.id);
    }
  }

  // ---- accident: contact + both stopped + both were recently moving + inside ----
  if (now_s >= accident_cooldown_until_) {
    for (size_t i = 0; i < tracks.size(); i++) {
      for (size_t j = i + 1; j < tracks.size(); j++) {
        const track& a = tracks[i]; const track& b = tracks[j];
        if (a.missed > 0 || b.missed > 0) continue;
        if (!is_vehicle(a.det.class_id) || !is_vehicle(b.det.class_id)) continue;
        if (a.det.confidence < cfg_.accident_conf || b.det.confidence < cfg_.accident_conf) continue;
        if (a.seen_count < 3 || b.seen_count < 3) continue;
        float iou = bbox_iou(a.det, b.det);
        bool contact = a.det.x0 < b.det.x1 + 2 && b.det.x0 < a.det.x1 + 2 &&
                       a.det.y0 < b.det.y1 + 2 && b.det.y0 < a.det.y1 + 2;
        bool overlap = contact || iou >= 0.03f;
        auto recently_moving = [&](const track& t) {
          auto it = last_moving_.find(t.id);
          return it != last_moving_.end() && (now_s - it->second) <= 2.5 && (now_s - it->second) >= 0.0;
        };
        // Same-approach nose-to-tail pairs are queues, not crashes (audit MEDIUM-4).
        bool same_approach = !a.approach.empty() && a.approach == b.approach;
        bool both_stopped = a.stopped && b.stopped && a.stop_duration_s >= cfg_.accident_stop_s &&
                            b.stop_duration_s >= cfg_.accident_stop_s;
        bool inside = in_intersection(a, cfg_, img.width, img.height, 1.3f) &&
                      in_intersection(b, cfg_, img.width, img.height, 1.3f);
        bool qualifies = overlap && both_stopped && inside && recently_moving(a) && recently_moving(b) && !same_approach;
        auto key = std::make_pair(std::min(a.id, b.id), std::max(a.id, b.id));
        if (qualifies) {
          int& cnt = accident_confirm_[key];
          cnt++;
          if (cnt >= 4) {
            char buf[256];
            snprintf(buf, sizeof(buf), "Accident detected: vehicles #%d and #%d stopped overlapping inside the intersection",
                     a.id, b.id);
            auto ev = make_event("ACCIDENT", buf, std::min(a.det.confidence, b.det.confidence), img, {&a, &b}, now_s);
            fired.push_back(ev);
            accident_confirm_.clear();
            accident_cooldown_until_ = now_s + 15.0;
            redlight_fired_tracks_.insert(a.id);
            redlight_fired_tracks_.insert(b.id);
            goto accident_done;
          }
        } else if (accident_confirm_.count(key)) {
          accident_confirm_[key] = std::max(0, accident_confirm_[key] - 1);  // decay, don't hard-reset on flicker
        }
      }
    }
  }
accident_done:;

  // ---- pedestrian in conflict: person in core box + vehicle near ----
  for (auto& t : tracks) {
    if (t.missed > 0 || t.det.class_id != 0 || t.seen_count < 3) continue;
    if (pedestrian_fired_tracks_.count(t.id)) continue;
    bool in_core = in_intersection(t, cfg_, img.width, img.height, 1.0f);
    if (!in_core) { pedestrian_confirm_[t.id] = 0; continue; }
    float nearest = 1e9f;
    for (auto& v : tracks) {
      if (!is_vehicle(v.det.class_id) || v.missed > 0) continue;
      float d = std::sqrt(std::pow(v.det.cx() - t.det.cx(), 2) + std::pow(v.det.cy() - t.det.cy(), 2));
      nearest = std::min(nearest, d);
    }
    if (nearest > 45.f) { pedestrian_confirm_[t.id] = 0; continue; }
    if (++pedestrian_confirm_[t.id] >= 5) {
      char buf[256];
      snprintf(buf, sizeof(buf), "Pedestrian #%d is inside the intersection with vehicles approaching", t.id);
      auto ev = make_event("PEDESTRIAN", buf, t.det.confidence, img, {&t}, now_s);
      fired.push_back(ev);
      pedestrian_fired_tracks_.insert(t.id);
    }
  }

  for (auto& t : tracks) prev_box_[t.id] = t.det;
  return fired;
}

}  // namespace signaleye
