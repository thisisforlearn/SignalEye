// SignalEye - Copyright (C) 2026 Vaibhav
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <atomic>
#include <memory>
#include <mutex>
#include <string>
#include <vector>
#include "config.hpp"
#include "types.hpp"

namespace signaleye {

class detector {
 public:
  virtual ~detector() = default;
  virtual std::vector<detection> detect(const frame& f) = 0;
  virtual const char* name() const = 0;
  virtual int input_size() const { return 640; }
  virtual float last_inference_ms() const { return last_ms_.load(); }
  virtual bool degraded() const { return false; }  // loaded but producing no usable output
 protected:
  std::atomic<float> last_ms_{0};
};

// Ground-truth passthrough used in simulation (boxes come from the sim scene).
// Clearly labelled "simulated" in the dashboard so it is never mistaken for real AI.
class simulated_detector : public detector {
 public:
  std::vector<detection> detect(const frame&) override { return pending_; }
  void set_pending(std::vector<detection> d) { pending_ = std::move(d); }
  const char* name() const override { return "simulated"; }
 private:
  std::vector<detection> pending_;
};

#if SIGNALEYE_HAS_ONNX
// Real YOLO (ultralytics export, COCO). Output [1,84,N] or [1,N,84].
class yolo_onnx_detector : public detector {
 public:
  explicit yolo_onnx_detector(const config& cfg);
  ~yolo_onnx_detector() override;
  std::vector<detection> detect(const frame& f) override;
  const char* name() const override { return "yolo11n-onnx"; }
  int input_size() const override { return input_size_; }
  bool ok() const { return ok_; }
  bool degraded() const override { return ok_ && degraded_.load(); }
  std::string error() const { return error_; }
 private:
  struct impl;
  std::unique_ptr<impl> p_;
  int input_size_ = 640;
  bool ok_ = false;
  std::atomic<bool> degraded_{false};
  float conf_snapshot_ = 0.35f, nms_snapshot_ = 0.45f;  // by-value config scalars (audit M3)
  std::string error_;
};
#endif

// Factory: sim mode -> simulated; otherwise ONNX if built+model exists, else falls
// back to a checker that returns nothing (dashboard shows detector name honestly).
std::unique_ptr<detector> make_detector(const config& cfg, bool sim_mode);

std::vector<detection> apply_nms(std::vector<detection> dets, float iou_thr);

}  // namespace signaleye
