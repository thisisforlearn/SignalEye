// SignalEye - Copyright (C) 2026 Vaibhav
// SPDX-License-Identifier: GPL-3.0-or-later
#include <cassert>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <iostream>
#include "config.hpp"
#include "detector.hpp"
#include "engine.hpp"
#include "signal.hpp"
#include "tracker.hpp"
#include "util.hpp"

using namespace signaleye;
static int failures = 0;
#define CHECK(cond, name) do { if (!(cond)) { std::cerr << "FAIL: " << name << "\n"; failures++; } else { std::cout << "ok: " << name << "\n"; } } while (0)

static detection box(float x, float y, float w = 40, float h = 24, int cls = 2, float conf = 0.9f) {
  detection d; d.x0 = x; d.y0 = y; d.x1 = x + w; d.y1 = y + h; d.class_id = cls; d.confidence = conf; return d;
}

int main() {
  // tracker: same object persists across jitter, second object gets new id
  {
    tracker tr;
    tr.update({box(100, 100)}, 0.1f);
    tr.update({box(104, 102)}, 0.1f);
    CHECK(tr.tracks().size() == 1 && tr.tracks()[0].id == 1, "tracker keeps id");
    tr.update({box(108, 104), box(300, 300)}, 0.1f);
    CHECK(tr.tracks().size() == 2, "tracker adds second");
  }
  // bbox iou
  CHECK(std::fabs(bbox_iou(box(0, 0), box(0, 0)) - 1.f) < 1e-5, "iou identical=1");
  CHECK(bbox_iou(box(0, 0), box(500, 500)) == 0.f, "iou disjoint=0");
  // NMS suppresses overlapping same-class, keeps different class
  {
    auto kept = apply_nms({box(0, 0, 40, 40, 2, 0.9f), box(2, 2, 40, 40, 2, 0.8f), box(0, 0, 40, 40, 0, 0.7f)}, 0.45f);
    CHECK(kept.size() == 2, "nms per-class");
  }
  // plate validation + fixes
  {
    std::string p = "DL01AB1234"; CHECK(validate_indian_plate(p) && p == "DL01AB1234", "plate valid");
    p = "DL0IAB1234"; CHECK(validate_indian_plate(p) && p == "DL01AB1234", "plate I->1 fix");
    p = "DL01AB12S4"; CHECK(validate_indian_plate(p) && p == "DL01AB1254", "plate S->5 fix");
    p = "1234"; CHECK(!validate_indian_plate(p), "plate too short rejected");
    p = "DL01AB12345"; /* 11 chars >10 rejected */ CHECK(!validate_indian_plate(p), "plate too long rejected");
  }
  // stop line crossing logic (normalized)
  {
    config cfg;
    CHECK(crossed_stop_line("NS_N", 0.5f, 0.30f, 0.5f, 0.45f, cfg), "NS_N crosses southbound");
    CHECK(!crossed_stop_line("NS_N", 0.5f, 0.45f, 0.5f, 0.48f, cfg), "NS_N already past no double");
    CHECK(crossed_stop_line("EW_W", 0.30f, 0.5f, 0.45f, 0.5f, cfg), "EW_W crosses eastbound");
    CHECK(crossed_stop_line("EW_E", 0.70f, 0.5f, 0.55f, 0.5f, cfg), "EW_E crosses westbound");
  }
  // approach assignment
  {
    config cfg;
    track t; t.det = box(300, 40, 40, 24); t.vy = 3;  // north half, vertical road
    CHECK(assign_approach(t, cfg, 640, 480) == "NS_N", "approach NS_N");
    t.det = box(40, 230, 40, 24); t.vx = 3;
    CHECK(assign_approach(t, cfg, 640, 480) == "EW_W", "approach EW_W");
  }
  // signal controller: legal cycle + no conflicting greens ever
  {
    config cfg; cfg.min_green_s = 1; cfg.max_green_s = 3; cfg.yellow_s = 0.5; cfg.all_red_s = 0.25;
    signal_controller sc(cfg);
    bool legal = true; bool saw_ns = false, saw_ew = false;
    for (int i = 0; i < 600; i++) {
      sc.tick(0.05f, 1, 1);
      if (sc.ns_color() != "R" && sc.ew_color() != "R") legal = false;
      if (sc.ns_color() == "G") saw_ns = true;
      if (sc.ew_color() == "G") saw_ew = true;
    }
    CHECK(legal, "signal never conflicting greens");
    CHECK(saw_ns && saw_ew, "signal cycles both axes");
  }
  // signal manual + emergency (legal sequencing: no instant green->red, no deadlock)
  {
    config cfg; cfg.min_green_s = 1; cfg.max_green_s = 3; cfg.yellow_s = 0.2; cfg.all_red_s = 0.1;
    signal_controller sc(cfg);
    sc.set_manual("all_red");
    bool saw_yellow = false;
    for (int i = 0; i < 40; i++) { sc.tick(0.05f, 1, 1); if (sc.ns_color() == "Y") saw_yellow = true; }
    CHECK(saw_yellow, "manual all_red passes through yellow");
    CHECK(sc.ns_color() == "R" && sc.ew_color() == "R", "manual all_red holds");
    sc.set_manual("auto");
    sc.trigger_emergency(1.f);
    sc.tick(0.05f, 1, 1);
    CHECK(sc.mode() == "EMERGENCY", "emergency mode");
  }
  // manual_ns requested while NS is yellow must still reach NS green (audit deadlock)
  {
    config cfg; cfg.min_green_s = 0.5; cfg.max_green_s = 1; cfg.yellow_s = 0.2; cfg.all_red_s = 0.1;
    signal_controller sc(cfg);
    sc.set_manual("manual_ew");
    for (int i = 0; i < 200 && sc.ew_color() != "G"; i++) sc.tick(0.05f, 0, 1);
    CHECK(sc.ew_color() == "G", "manual_ew reaches green");
    sc.set_manual("manual_ns");
    for (int i = 0; i < 200 && sc.ns_color() != "G"; i++) sc.tick(0.05f, 1, 0);
    CHECK(sc.ns_color() == "G", "manual_ns from EW green reaches NS green via yellow/allred");
    // now: heading to manual_ew puts NS on yellow; request manual_ns mid-yellow
    // (the old all-red deadlock path) and assert it still reaches NS green.
    sc.set_manual("manual_ew");
    for (int i = 0; i < 200 && sc.ns_color() != "Y"; i++) sc.tick(0.05f, 1, 0);
    CHECK(sc.ns_color() == "Y", "manual_ew puts NS on yellow");
    sc.set_manual("manual_ns");
    bool reached = false;
    for (int i = 0; i < 400; i++) { sc.tick(0.05f, 1, 0); if (sc.ns_color() == "G") { reached = true; break; } }
    CHECK(reached, "manual_ns during NS yellow does not deadlock all-red");
  }
  // letterbox produces square output; avi path rejects empty
  {
    frame f; f.width = 640; f.height = 480; f.rgb.assign(640 * 480 * 3, 128);
    util::letterbox_info lb;
    frame out = util::letterbox(f, 416, lb);
    CHECK(out.width == 416 && out.height == 416 && !out.empty(), "letterbox square");
    CHECK(!util::write_avi_mjpg("evidence/_test_empty.avi", {}, 640, 480), "avi rejects empty");
  }
  // config defaults sane
  {
    config c = load_config("__definitely_missing_config__.json");
    CHECK(c.port == 8080 && c.source == "sim", "config defaults");
  }
  // engine: red-light candidate survives a missed (flicker) inference (audit CRITICAL-1 loop2)
  {
    config cfg;
    cfg.evidence_dir = "build/test-evidence";
    std::error_code ec;
    std::filesystem::remove_all(cfg.evidence_dir, ec);
    engine eng(cfg);
    signal_controller sc(cfg);  // NS_GREEN => EW red
    frame img; img.width = 640; img.height = 480; img.rgb.assign(640 * 480 * 3, 90);
    auto mk = [](float front_x, int missed) {
      track t;
      t.id = 7; t.approach = "EW_W"; t.seen_count = 10; t.missed = missed;
      t.speed = 60.f; t.det = box(front_x - 50, 228, 50, 24, 2, 0.9f);
      return t;
    };
    // EW_W effective line = 0.5-0.100+0.02 = 0.42 -> 268.8px. Approach under red:
    eng.tick(img, {mk(240, 0)}, sc, 0.0, 0.2);
    eng.tick(img, {mk(255, 0)}, sc, 0.2, 0.2);
    eng.tick(img, {mk(260, 0)}, sc, 0.4, 0.2);
    eng.tick(img, {mk(265, 0)}, sc, 0.6, 0.2);
    eng.tick(img, {mk(275, 0)}, sc, 0.8, 0.2);   // front crosses eff line here -> candidate
    auto flicker = eng.tick(img, {mk(282, 1)}, sc, 1.0, 0.2);  // detector flicker: missed
    CHECK(flicker.empty(), "no event on flicker tick itself");
    auto confirm = eng.tick(img, {mk(295, 0)}, sc, 1.2, 0.2);  // live again beyond line
    bool fired = false;
    for (auto& e : confirm) if (e.type == "RED_LIGHT") fired = true;
    CHECK(fired, "RED_LIGHT confirmed across missed inference");
    std::filesystem::remove_all(cfg.evidence_dir, ec);
  }
  if (failures) { std::cerr << failures << " FAILURES\n"; return 1; }
  std::cout << "ALL TESTS PASSED\n";
  return 0;
}
