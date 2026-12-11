// SignalEye - Copyright (C) 2026 Vaibhav
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <string>

namespace signaleye {

struct config {
  // camera source: "sim" | "esp32" | "image"
  std::string source = "sim";
  std::string esp32_url = "http://192.168.1.50";  // esp32cam base URL
  std::string image_path;                        // for source=image
  int capture_interval_ms = 200;                 // esp32 still polling
  std::string scenario = "normal";               // normal|redlight|accident|queue

  // detector
  std::string model_path = "models/yolo11n.onnx";
  int input_size = 640;  // used when the ONNX graph has a dynamic input
  float confidence = 0.35f;
  float nms_iou = 0.45f;
  int infer_every_frames = 3;
  int ort_threads = 0;  // 0 = cores-1 (min 1)

  // signal timing (seconds)
  float min_green_s = 6.f, max_green_s = 25.f, yellow_s = 2.f, all_red_s = 1.f;
  float ped_walk_s = 8.f;

  // zones, normalized 0..1 (tune to your camera view)
  float inter_x0 = 0.40f, inter_y0 = 0.40f, inter_x1 = 0.60f, inter_y1 = 0.60f;
  float stop_ns = 0.117f;  // NS stop lines at y = 0.5 -/+ stop_ns (matches sim stop lines;
                           // for a real camera, set these to where cars actually stop)
  float stop_ew = 0.100f;
  float stop_margin = 0.02f;  // violation threshold sits this far INSIDE the line:
                              // braking creep to the line != running the red

  // events
  float red_conf = 0.45f, accident_conf = 0.50f;
  float accident_stop_s = 1.0f;

  // evidence
  std::string evidence_dir = "evidence";
  float clip_seconds = 5.f;

  // plate OCR (optional; files may not exist -> crops saved, plate empty)
  std::string plate_model = "models/plate_rec.onnx";
  std::string plate_charset = "models/plate_charset.txt";

  // alerts (all optional, filled in config.json by the owner; never commit secrets)
  std::string webhook_url;
  std::string email_api_url, email_api_key, email_to;
  std::string gsm_port;        // e.g. COM5 or /dev/ttyUSB0; empty = disabled
  std::string gsm_http_url;    // A7670C HTTP POST target (relay that emails)
  std::string gsm_apn;
  std::string sms_numbers_csv; // "98...,97..."

  // lights backend: "virtual" | "esp32" | "serial"
  std::string light_backend = "virtual";
  std::string light_esp32_url;  // defaults to esp32_url
  std::string light_serial_port;
  std::string esp32_token;      // optional shared secret sent as X-SignalEye-Token

  // dashboard
  std::string host = "127.0.0.1";
  int port = 8080;
  std::string dashboard_token;  // REQUIRED when host is not loopback; optional on loopback
  bool valid = true;            // false when config.json failed to parse (defaults in use)

  int sim_width = 640, sim_height = 480;
  float sim_speed = 1.f;  // simulation clock multiplier
};

// Missing file -> defaults. Partial JSON -> defaults filled in. Malformed -> defaults + warning printed.
config load_config(const std::string& path);

}  // namespace signaleye
