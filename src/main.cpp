// SignalEye - Copyright (C) 2026 Vaibhav
// SPDX-License-Identifier: GPL-3.0-or-later
// SignalEye: AI traffic light & intersection guardian.
// ESP32-CAM sees the intersection -> mini-PC C++ engine (YOLO11n ONNX, CPU-only)
// tracks vehicles, adapts the 2-phase signal, confirms red-light/accident
// events over multiple frames, saves photo + 3-5s clip evidence, and alerts
// by webhook / email-API / A7670C GSM (SMS + HTTP photo POST) + dashboard.
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <map>
#include <set>
#include <thread>
#include "alerts.hpp"
#include "config.hpp"
#include "detector.hpp"
#include "engine.hpp"
#include "lights.hpp"
#include "server.hpp"
#include "signal.hpp"
#include "sources.hpp"
#include "tracker.hpp"
#include "util.hpp"

namespace fs = std::filesystem;
using namespace signaleye;

static std::atomic<bool> g_quit{false};
static void on_signal(int) { g_quit = true; }

static void print_help() {
  std::cout << "SignalEye (by Vaibhav) - AI traffic light\n"
            << "Usage: signaleye [options]\n"
            << "  --config <path>     config.json (default: config.json, else defaults)\n"
            << "  --source sim|esp32|image\n"
            << "  --esp32 http://IP   ESP32-CAM base URL (camera + lights)\n"
            << "  --image <file>      loop a still image (detector smoke test)\n"
            << "  --scenario normal|redlight|accident|queue   (sim)\n"
            << "  --port <n>          dashboard port (default 8080)\n"
            << "  --duration <sec>    run for N seconds then exit (0 = forever)\n"
            << "  --headless          do not print dashboard URL hint\n";
}

int main(int argc, char** argv) {
  std::string config_path = "config.json";
  double duration_s = 0;
  bool headless = false;
  std::string arg_source, arg_esp32, arg_image, arg_scenario;
  int arg_port = 0;
  for (int i = 1; i < argc; i++) {
    std::string a = argv[i];
    auto val = [&]() -> std::string {
      if (i + 1 >= argc) { std::cerr << "missing value for " << a << "\n"; std::exit(2); }
      return argv[++i];
    };
    try {
      if (a == "--help" || a == "-h") { print_help(); return 0; }
      else if (a == "--config") config_path = val();
      else if (a == "--source") arg_source = val();
      else if (a == "--esp32") arg_esp32 = val();
      else if (a == "--image") arg_image = val();
      else if (a == "--scenario") arg_scenario = val();
      else if (a == "--port") arg_port = std::stoi(val());
      else if (a == "--duration") duration_s = std::stod(val());
      else if (a == "--headless") headless = true;
      else { std::cerr << "unknown option: " << a << " (try --help)\n"; return 2; }
    } catch (const std::exception& e) {
      std::cerr << "bad value for " << a << ": " << e.what() << "\n";
      return 2;
    }
  }
  std::signal(SIGINT, on_signal);
  std::signal(SIGTERM, on_signal);

  std::string exe_dir = argc > 0 ? fs::path(argv[0]).parent_path().string() : std::string(".");
  if (exe_dir.empty()) exe_dir = ".";
  if (!fs::exists(config_path) && config_path == "config.json" && fs::exists(exe_dir + "/config.json"))
    config_path = exe_dir + "/config.json";

  util::progress("starting SignalEye", 0.05f);
  config cfg = load_config(config_path);
  if (!cfg.valid)
    std::cerr << "\n*** CONFIG INVALID - built-in defaults in use; alerts/lights backends may be OFF ***\n";
  if (!arg_source.empty()) cfg.source = arg_source;
  if (!arg_esp32.empty()) { cfg.esp32_url = arg_esp32; cfg.light_esp32_url = arg_esp32; }
  if (!arg_image.empty()) { cfg.image_path = arg_image; if (arg_source.empty()) cfg.source = "image"; }
  if (!arg_scenario.empty()) cfg.scenario = arg_scenario;
  if (arg_port > 0) cfg.port = arg_port;
  if (cfg.source == "esp32" && cfg.light_backend == "virtual") cfg.light_backend = "esp32";
  // model path: fall back to exe-relative location (installed layout)
  if (cfg.source != "sim" && !fs::exists(cfg.model_path) && fs::exists(exe_dir + "/" + cfg.model_path))
    cfg.model_path = exe_dir + "/" + cfg.model_path;
  util::progress("starting SignalEye - config loaded", 0.20f);

  bool sim_mode = cfg.source == "sim";
  auto det = make_detector(cfg, sim_mode);
  if (std::string(det->name()) == "none")
    std::cerr << "*** WARNING: no working detector - signal will cycle BLIND (demand=0). Fix model/deps. ***\n";
  util::progress("starting SignalEye - detector ready (" + std::string(det->name()) + ")", 0.45f);

  auto src = make_source(cfg);
  auto lights = make_light_backend_uptr(cfg);
  auto* async_lights = dynamic_cast<async_light_backend*>(lights.get());
  alert_dispatcher alerts(cfg);
  engine eng(cfg);
  signal_controller sig(cfg);
  tracker trk(0.25f, 6, 8.f);  // stopped < 8 px/s
  util::progress("starting SignalEye - engine ready", 0.65f);

  std::string www_dir = "www";
  if (!fs::exists(www_dir + "/index.html")) {
    if (fs::exists(exe_dir + "/www/index.html")) www_dir = exe_dir + "/www";
    else if (fs::exists("../www/index.html")) www_dir = "../www";
  }
  dashboard_server server(cfg.host, cfg.port, www_dir, cfg.evidence_dir, cfg.dashboard_token);
  {
    bool lb = cfg.host == "127.0.0.1" || cfg.host == "localhost" || cfg.host == "::1";
    if (!lb && cfg.dashboard_token.size() < 16) {
      std::cerr << "FATAL: non-loopback dashboard bind requires dashboard.token of at least 16 characters (audit M-2)\n";
      return 3;
    }
  }
  if (!server.start()) {
    std::cerr << "FATAL: dashboard failed to listen on " << cfg.host << ":" << cfg.port << " (port in use?)\n";
    return 3;
  }
  util::progress_done("starting SignalEye - dashboard listening");
  if (!headless) {
    std::cout << "Dashboard:  http://" << cfg.host << ":" << cfg.port << "\n";
    std::cout << "Mode:       source=" << cfg.source << " detector=" << det->name()
              << " lights=" << lights->name() << "\n";
    if (sim_mode) std::cout << "Simulation: scenarios can be switched from the dashboard.\n";
    std::cout << "Press Ctrl+C to stop.\n";
  }

  auto sim_src = dynamic_cast<sim_source*>(src.get());
  auto sim_det = dynamic_cast<simulated_detector*>(det.get());

  const auto t_start = std::chrono::steady_clock::now();
  auto now_s = [&]() { return std::chrono::duration<double>(std::chrono::steady_clock::now() - t_start).count(); };
  double last_frame_t = 0, last_infer_t = 0, last_hb_t = -1, last_progress_t = -1;
  double fps_ema = 0;
  long long frame_no = 0, infer_no = 0;
  double infer_ms_sum = 0;
  std::string last_ns = "?", last_ew = "?";
  long long src_fail_streak = 0;
  double fail_since = -1;
  double last_wd_t = 0;  // watchdog tick clock (post-capture, audit CRITICAL-2)
  bool watchdog_held = false;
  double last_watchdog_log = -1;
  std::string pre_outage_mode, pre_outage_target;  // restored on recovery (audit L3)
  double last_outage_snap = -1;
  unsigned long long last_revision = 0;
  std::map<int, std::string> latched_approach;

  lights->set("R", "R");

  while (!g_quit.load()) {
    double t_pre = now_s();
    if (duration_s > 0 && t_pre >= duration_s) break;

    std::string act;
    while (server.pop_control(act)) {
      if (watchdog_held && act != "all_red" && act != "emergency") {
        std::cout << "[watchdog] ignoring control '" << act << "' during camera outage (held all-red)\n";
        continue;  // audit HIGH-1: outage hold cannot be overridden blind
      }
      if (act == "auto") sig.set_manual("auto");
      else if (act == "manual_ns") sig.set_manual("manual_ns");
      else if (act == "manual_ew") sig.set_manual("manual_ew");
      else if (act == "all_red") sig.set_manual("all_red");
      else if (act == "emergency") {
        sig.trigger_emergency(60.f);
        lights->buzzer_pattern(2.f);  // async worker: never blocks
      } else if (act == "pedestrian_call") sig.call_pedestrian();
      else if (act.rfind("scenario_", 0) == 0 && sim_src) {
        sim_src->set_scenario(scenario_from_string(act.substr(9)));
        std::cout << "[sim] scenario -> " << act.substr(9) << "\n";
      }
    }

    if (sim_src) sim_src->set_lights(sig.ns_color(), sig.ew_color());
    frame f;
    if (!src->next(f)) {
      double t_now = now_s();  // AFTER the blocking capture returns (audit CRITICAL-2)
      src_fail_streak++;
      if (fail_since < 0) { fail_since = t_now; last_wd_t = t_now; }
      double down = t_now - fail_since;
      eng.tick_idle(t_now);
      for (auto& ev : eng.take_clip_ready()) alerts.dispatch(ev);
      if (down > 3.0 && !watchdog_held) {
        watchdog_held = true;
        pre_outage_mode = sig.mode();
        pre_outage_target = sig.manual_target();
        sig.set_manual("all_red");
        std::cerr << "[watchdog] no frames for " << down << "s - holding lights all-red from host\n";
      }
      if (watchdog_held) {
        sig.set_manual("all_red");  // re-assert every tick (audit HIGH-1)
        double dt_wd = std::clamp(t_now - last_wd_t, 0.001, 10.0);  // real elapsed (audit M1: no 0.5s clamp)
        last_wd_t = t_now;
        sig.tick((float)dt_wd, 0, 0);
        if (sig.ns_color() != last_ns || sig.ew_color() != last_ew) {
          last_ns = sig.ns_color(); last_ew = sig.ew_color();
          lights->set(last_ns, last_ew);
        }
        if (t_now - last_hb_t >= 1.0) { last_hb_t = t_now; lights->heartbeat(); }
        if (t_now - last_watchdog_log > 10.0) {
          last_watchdog_log = t_now;
          std::cerr << "[watchdog] still no frames (" << (long long)down << "s) - lights held all-red\n";
        }
        if (t_now - last_outage_snap >= 1.0) {  // keep dashboard honest during outage (audit M1)
          last_outage_snap = t_now;
          state_snapshot snap;
          snap.phase = phase_name(sig.get_phase());
          snap.ns = sig.ns_color(); snap.ew = sig.ew_color();
          snap.mode = "SOURCE_LOST";
          snap.camera = src->name();
          snap.detector_name = det->name();
          snap.detector_degraded = det->degraded();
          snap.scenario = scenario_name(src->get_scenario());
          snap.countdown_s = std::max(0.f, sig.countdown_s());
          snap.fps = 0; snap.inference_ms = det->last_inference_ms();
          snap.events_total = (int)eng.events().size();
          snap.alerts_sent = alerts.sent_count();
          snap.uptime_s = t_now;
          snap.lights_ok = async_lights ? async_lights->link_ok() : true;
          server.update(snap, {});
          if (eng.revision() != last_revision) {  // audit L5: outage clip finishes reach dashboard
            last_revision = eng.revision();
            server.set_events(eng.events());
          }
        }
      }
      if (src_fail_streak == 1 || src_fail_streak % 50 == 0)
        std::cerr << "[source] no frame from " << src->name() << " (retrying...)\n";
      std::this_thread::sleep_for(std::chrono::milliseconds(50));
      continue;
    }
    if (src_fail_streak > 0) {
      std::cout << "[source] recovered\n";
      src_fail_streak = 0; fail_since = -1;
      if (watchdog_held) {
        watchdog_held = false;
        if (pre_outage_mode == "MANUAL" && !pre_outage_target.empty()) {
          sig.set_manual(pre_outage_target);  // audit L3: restore operator's prior choice
          std::cout << "[watchdog] camera back - restoring prior manual mode (" << pre_outage_target << ")\n";
        } else {
          sig.set_manual("auto");
          std::cout << "[watchdog] camera back - AI control resumed\n";
        }
      }
    }
    double t = now_s();  // timestamp AFTER capture returns
    frame_no++;

    double dt_frame = std::clamp(t - last_frame_t, 0.001, 0.5);
    last_frame_t = t;
    double fps_inst = 1.0 / std::max(dt_frame, 1e-6);
    fps_ema = fps_ema == 0 ? fps_inst : fps_ema * 0.9 + fps_inst * 0.1;

    {
      static double last_ring_push = -1;
      if (t - last_ring_push >= 0.08) { last_ring_push = t; eng.push_frame(util::encode_jpeg(f, 75), t); }
    }
    eng.tick_idle(t);

    bool do_infer = (frame_no == 1) || (cfg.infer_every_frames <= 1) || (frame_no % cfg.infer_every_frames == 0);
    if (do_infer) {
      double dt_infer = std::clamp(t - last_infer_t, 0.01, 2.0);
      last_infer_t = t;
      std::vector<detection> dets;
      try {
        if (sim_det && sim_src) sim_det->set_pending(sim_src->ground_truth());
        dets = det->detect(f);
      } catch (const std::exception& e) {
        std::cerr << "[detector] exception: " << e.what() << "\n";
      }
      infer_no++;
      infer_ms_sum += det->last_inference_ms();
      {
        static const bool dbgdet = std::getenv("SIGNALEYE_DEBUG_DET") != nullptr;
        if (dbgdet) {
          std::cout << "[dbg-det] dets=" << dets.size();
          for (auto& d : dets) std::cout << " " << class_name(d.class_id) << ":" << (int)(d.confidence * 100);
          std::cout << " ms=" << det->last_inference_ms() << "\n";
        }
      }
      std::vector<detection> filt;
      for (auto& d : dets) if (is_vehicle(d.class_id) || d.class_id == 0) filt.push_back(d);
      trk.update(filt, (float)dt_infer);

      // live + tracker-retained tracks (missed<=max) to the engine so
      // red-light candidates survive flicker (audit CRITICAL-1)
      std::vector<track> all_tracks = trk.tracks();
      std::vector<track> live;
      for (auto& tr : all_tracks) if (tr.missed == 0) live.push_back(tr);
      // approach latching over RETAINED tracks (audit MEDIUM-3)
      {
        std::set<int> retained_ids;
        for (auto& tr : all_tracks) {
          retained_ids.insert(tr.id);
          if (tr.missed > 0) continue;  // audit M3: never re-latch from stale det/decayed velocity
          bool in_core = in_intersection(tr, cfg, f.width, f.height, 0.9f);
          auto it = latched_approach.find(tr.id);
          if (in_core && it != latched_approach.end()) tr.approach = it->second;
          else { tr.approach = assign_approach(tr, cfg, f.width, f.height); latched_approach[tr.id] = tr.approach; }
        }
        for (auto it = latched_approach.begin(); it != latched_approach.end();)
          if (!retained_ids.count(it->first)) it = latched_approach.erase(it); else ++it;
        for (auto& tr : all_tracks) { auto it = latched_approach.find(tr.id); if (it != latched_approach.end()) tr.approach = it->second; }
        live.clear();
        for (auto& tr : all_tracks) if (tr.missed == 0) live.push_back(tr);
      }

      int ns_dem = 0, ew_dem = 0;
      for (auto& tr : live) {
        if (!is_vehicle(tr.det.class_id)) continue;
        if (is_ns_approach(tr.approach)) ns_dem++; else ew_dem++;
      }
      // exactly ONE signal tick per inference, dt-normalized (audit C-1)
      sig.tick((float)dt_infer, ns_dem, ew_dem);
      if (sig.ns_color() != last_ns || sig.ew_color() != last_ew) {
        last_ns = sig.ns_color(); last_ew = sig.ew_color();
        lights->set(last_ns, last_ew);
      }
      auto new_events = eng.tick(f, all_tracks, sig, t, (float)dt_infer);
      for (auto& ev : new_events) {
        std::cout << "[event] #" << ev.id << " " << ev.type << " - " << ev.description
                  << (ev.plate.empty() ? "" : " plate=") << ev.plate << "\n";
        if (ev.type == "ACCIDENT") lights->buzzer_pattern(3.f);
        if (ev.type == "PEDESTRIAN") alerts.dispatch(ev);  // JPEG-only, immediate (audit HIGH-8)
      }
      if (eng.revision() != last_revision) {
        last_revision = eng.revision();
        server.set_events(eng.events());
      }
    }
    for (auto& ev : eng.take_clip_ready()) alerts.dispatch(ev);  // clip final: NOW alerts carry evidence

    if (t - last_hb_t >= 1.0) { last_hb_t = now_s(); lights->heartbeat(); }

    // snapshot (counts from live tracks)
    state_snapshot snap;
    snap.phase = phase_name(sig.get_phase());
    snap.ns = sig.ns_color(); snap.ew = sig.ew_color();
    snap.mode = sim_mode && sig.mode() == "AI" ? "SIM" : (watchdog_held ? "SOURCE_LOST" : sig.mode());
    if (sim_mode && sig.mode() != "AI") snap.mode = sig.mode();
    snap.camera = src->name();
    snap.detector_name = det->name();
    snap.scenario = scenario_name(src->get_scenario());
    snap.countdown_s = std::max(0.f, sig.countdown_s());
    snap.fps = (float)fps_ema;
    snap.inference_ms = det->last_inference_ms();
    snap.events_total = (int)eng.events().size();
    snap.alerts_sent = alerts.sent_count();
    snap.uptime_s = t;
    snap.ped_call_active = sig.pedestrian_active();
    snap.lights_ok = async_lights ? async_lights->link_ok() : true;
    snap.detector_degraded = det->degraded();
    {
      const std::vector<track>& src_tracks = trk.tracks();
      for (auto& tr : src_tracks) {
        if (tr.missed > 0) continue;
        auto it = latched_approach.find(tr.id);
        std::string appr = it != latched_approach.end() ? it->second : tr.approach;
        if (tr.det.class_id == 0) { snap.pedestrians++; continue; }
        if (appr.rfind("NS", 0) == 0) snap.ns_vehicles++; else if (!appr.empty()) snap.ew_vehicles++;
        if (tr.stopped && !in_intersection(tr, cfg, f.width, f.height, 1.2f)) snap.queue_total++;
      }
    }

    std::vector<uint8_t> ann_jpeg;
    if (server.stream_subscribers() > 0) {
      frame ann = f;
      int ix0 = (int)(cfg.inter_x0 * f.width), iy0 = (int)(cfg.inter_y0 * f.height);
      int ix1 = (int)(cfg.inter_x1 * f.width), iy1 = (int)(cfg.inter_y1 * f.height);
      util::draw_rect(ann, ix0, iy0, ix1, iy1, 110, 110, 110, 1);
      for (auto& tr : trk.tracks()) {
        if (tr.missed > 0) continue;
        bool person = tr.det.class_id == 0;
        uint8_t r = person ? 60 : (tr.stopped ? 240 : 80);
        uint8_t g = person ? 210 : (tr.stopped ? 180 : 220);
        uint8_t b = person ? 230 : 90;
        util::draw_rect(ann, (int)tr.det.x0, (int)tr.det.y0, (int)tr.det.x1, (int)tr.det.y1, r, g, b, 2);
        std::string lab = std::string(class_name(tr.det.class_id)) + " #" + std::to_string(tr.id);
        util::draw_text(ann, std::max(0, (int)tr.det.x0), std::max(0, (int)tr.det.y0 - 12), lab, r, g, b, 1);
      }
      {
        char hud[96];
        snprintf(hud, sizeof(hud), "NS:%s EW:%s %s", sig.ns_color().c_str(), sig.ew_color().c_str(), phase_name(sig.get_phase()));
        std::string hud_s = hud;
        int hud_w = (int)hud_s.size() * 4 * 2 + 8;
        for (int y = 4; y < 20; y++) for (int x = 6; x < 6 + hud_w; x++) util::set_px(ann, x, y, 12, 12, 14);
        util::draw_text(ann, 8, 6, hud_s, 235, 235, 230, 2);
      }
      ann_jpeg = util::encode_jpeg(ann, 75);
    }
    server.update(snap, std::move(ann_jpeg));

    if (duration_s > 0 && t - last_progress_t >= 0.25) {
      last_progress_t = t;
      util::progress("running", (float)(t / duration_s));
    }
  }

  util::progress_done("stopping");
  eng.finish_all_clips(now_s());
  for (auto& ev : eng.take_clip_ready()) alerts.dispatch(ev);
  server.set_events(eng.events());
  lights->set("R", "R");
  if (async_lights && !async_lights->flush(3000))
    std::cerr << "[shutdown] WARNING: final all-red not confirmed delivered within 3s\n";
  if (!alerts.flush(5000))
    std::cerr << "[shutdown] WARNING: alert queue not drained within 5s (draining continues in background thread)\n";
  server.stop();
  double elapsed = now_s();
  std::cout << "SignalEye stopped. uptime=" << (long long)elapsed << "s frames=" << frame_no
            << " inferences=" << infer_no
            << " avg_inference_ms=" << (infer_no ? infer_ms_sum / (double)infer_no : 0)
            << " events=" << eng.events().size() << " alerts_sent=" << alerts.sent_count()
            << " alerts_dropped=" << alerts.dropped_count() << "\n";
  std::cout << "Evidence saved in " << cfg.evidence_dir << "/\n";
  return 0;
}
