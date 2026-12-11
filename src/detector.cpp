// SignalEye - Copyright (C) 2026 Vaibhav
// SPDX-License-Identifier: GPL-3.0-or-later
#include "detector.hpp"
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <thread>
#if SIGNALEYE_HAS_ONNX
#include <onnxruntime_cxx_api.h>
#include "util.hpp"
#endif

namespace signaleye {

std::vector<detection> apply_nms(std::vector<detection> dets, float iou_thr) {
  // Drop non-finite-confidence detections first (audit L1: NaN breaks sort ordering).
  dets.erase(std::remove_if(dets.begin(), dets.end(),
                            [](const detection& d) { return !std::isfinite(d.confidence); }),
             dets.end());
  std::sort(dets.begin(), dets.end(), [](const detection& a, const detection& b) { return a.confidence > b.confidence; });
  std::vector<detection> kept;
  for (auto& d : dets) {
    bool sup = false;
    for (auto& k : kept) {
      if (k.class_id != d.class_id) continue;
      float x0 = std::max(k.x0, d.x0), y0 = std::max(k.y0, d.y0);
      float x1 = std::min(k.x1, d.x1), y1 = std::min(k.y1, d.y1);
      float inter = std::max(0.f, x1 - x0) * std::max(0.f, y1 - y0);
      float uni = k.w() * k.h() + d.w() * d.h() - inter;
      if (uni > 0 && inter / uni > iou_thr) { sup = true; break; }
    }
    if (!sup) kept.push_back(d);
  }
  return kept;
}

#if SIGNALEYE_HAS_ONNX
struct yolo_onnx_detector::impl {
  std::mutex detect_m;  // serializes detect() - buffers below are reused (audit H1)
  std::atomic<int> err_count{0};
  Ort::Env env{ORT_LOGGING_LEVEL_WARNING, "signaleye"};
  std::unique_ptr<Ort::Session> session;
  Ort::MemoryInfo mem = Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeCPU);
  std::string in_name;
  std::string out_name;  // cached at load (no per-inference allocation)
  int in_w = 640, in_h = 640;
  bool layout_warned = false;
  bool shape_warned = false;
  // reused work buffers (avoid ~5MB alloc per inference on the mini-PC)
  std::vector<float> tensor;
  frame letterboxed;
};

yolo_onnx_detector::yolo_onnx_detector(const config& cfg) : p_(std::make_unique<impl>()) {
  conf_snapshot_ = cfg.confidence;
  nms_snapshot_ = cfg.nms_iou;
  try {
    Ort::SessionOptions opts;
    int thr = cfg.ort_threads > 0 ? cfg.ort_threads
                                  : std::max(1, (int)std::thread::hardware_concurrency() - 1);
    opts.SetIntraOpNumThreads(thr);
    opts.SetGraphOptimizationLevel(GraphOptimizationLevel::ORT_ENABLE_ALL);
    std::ifstream mf(cfg.model_path, std::ios::binary);
    if (!mf) throw std::runtime_error("cannot open model file: " + cfg.model_path);
    std::vector<char> model_bytes((std::istreambuf_iterator<char>(mf)), std::istreambuf_iterator<char>());
    if (model_bytes.empty()) throw std::runtime_error("model file empty: " + cfg.model_path);
    p_->session = std::make_unique<Ort::Session>(p_->env, model_bytes.data(), model_bytes.size(), opts);
    auto in = p_->session->GetInputNameAllocated(0, Ort::AllocatorWithDefaultOptions());
    p_->in_name = in.get() ? std::string(in.get()) : "images";
    auto outnm = p_->session->GetOutputNameAllocated(0, Ort::AllocatorWithDefaultOptions());
    p_->out_name = outnm.get() ? std::string(outnm.get()) : "output0";
    auto shape = p_->session->GetInputTypeInfo(0).GetTensorTypeAndShapeInfo().GetShape();
    // Validate int64 dims BEFORE casting (audit M1): cap at 16384, else default.
    if (shape.size() == 4 && shape[2] > 0 && shape[2] <= 16384 && shape[3] > 0 && shape[3] <= 16384) {
      p_->in_h = (int)shape[2]; p_->in_w = (int)shape[3];
    } else { p_->in_h = p_->in_w = std::clamp(cfg.input_size, 64, 16384); }
    input_size_ = p_->in_w;
    ok_ = true;
    std::cout << "[detector] ONNX loaded: " << cfg.model_path << " input=" << p_->in_w << "x" << p_->in_h
              << " threads=" << thr << "\n";
  } catch (const std::exception& e) {
    error_ = e.what();
    std::cerr << "[detector] WARNING failed to load " << cfg.model_path << ": " << e.what() << "\n";
  }
}
yolo_onnx_detector::~yolo_onnx_detector() = default;

std::vector<detection> yolo_onnx_detector::detect(const frame& f) {
  std::lock_guard<std::mutex> lock(p_->detect_m);  // audit H1: reused buffers are not thread-safe
  std::vector<detection> out;
  if (!ok_ || f.empty()) return out;
  auto t0 = std::chrono::steady_clock::now();
  try {
    const int TW = p_->in_w, TH = p_->in_h;
    util::letterbox_info lb;
    p_->letterboxed = util::letterbox_rect(f, TW, TH, lb);
    const frame& in = p_->letterboxed;
    p_->tensor.assign((size_t)3 * TW * TH, 0.f);
    float* tensor = p_->tensor.data();
    const size_t plane = (size_t)TW * TH;
    for (size_t i = 0; i < plane; i++) {
      tensor[i] = in.rgb[i * 3 + 0] / 255.f;
      tensor[plane + i] = in.rgb[i * 3 + 1] / 255.f;
      tensor[2 * plane + i] = in.rgb[i * 3 + 2] / 255.f;
    }
    std::array<int64_t, 4> dims{1, 3, TH, TW};
    Ort::Value input = Ort::Value::CreateTensor<float>(p_->mem, tensor, p_->tensor.size(), dims.data(), dims.size());
    const char* ins[]{p_->in_name.c_str()};
    const char* outs[]{p_->out_name.c_str()};
    auto results = p_->session->Run(Ort::RunOptions{nullptr}, ins, &input, 1, outs, 1);
    if (results.empty()) return out;
    auto& r0 = results[0];
    auto info = r0.GetTensorTypeAndShapeInfo();
    auto oshape = info.GetShape();
    if (info.GetElementType() != ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT || oshape.size() != 3) {
      degraded_ = true;
      if (!p_->shape_warned) {
        p_->shape_warned = true;
        std::cerr << "[detector] WARNING unsupported output (rank/type) - expecting float32 [1,84,N] or [1,N,84]; returning no detections\n";
      }
      return out;
    }
    const float* data = r0.GetTensorData<float>();
    // Batch/dims/numel validation (audit M2): never index an unchecked shape.
    if (oshape.size() != 3 || oshape[0] != 1 || oshape[1] <= 0 || oshape[2] <= 0 ||
        oshape[1] > INT_MAX || oshape[2] > INT_MAX ||
        (__int128)oshape[1] * oshape[2] != (__int128)info.GetElementCount() ||
        (info.GetElementCount() > 0 && data == nullptr)) {
      degraded_ = true;
      if (!p_->shape_warned) {
        p_->shape_warned = true;
        std::cerr << "[detector] WARNING unsupported output shape/batch - returning no detections\n";
      }
      return out;
    }
    int dim1 = (int)oshape[1], dim2 = (int)oshape[2];
    bool transposed = (dim1 == 84);  // [1,84,N]
    int N = transposed ? dim2 : dim1;
    int C = transposed ? dim1 : dim2;
    if (C != 84) {
      degraded_ = true;
      if (!p_->layout_warned) {
        p_->layout_warned = true;
        std::cerr << "[detector] WARNING unsupported output layout C=" << C << " (expected 84); returning no detections\n";
      }
      return out;
    }
    int ncls = C - 4;
    degraded_ = false;  // valid layout seen: clear sticky flag (audit M5)
    std::vector<detection> raw;
    raw.reserve(256);
    for (int i = 0; i < N; i++) {
      auto at = [&](int c) { return transposed ? data[(size_t)c * N + i] : data[(size_t)i * C + c]; };
      float best = -1; int bestc = -1;
      for (int c = 0; c < ncls; c++) {
        float v = at(4 + c);
        if (v > best) { best = v; bestc = c; }
      }
      if (best < conf_snapshot_ || bestc < 0) continue;
      float cx = at(0), cy = at(1), w = at(2), h = at(3);
      if (!(w > 0 && h > 0)) continue;
      detection d;
      d.class_id = bestc;
      d.confidence = best;
      d.x0 = (cx - w * 0.5f - lb.pad_x) / lb.scale;
      d.y0 = (cy - h * 0.5f - lb.pad_y) / lb.scale;
      d.x1 = (cx + w * 0.5f - lb.pad_x) / lb.scale;
      d.y1 = (cy + h * 0.5f - lb.pad_y) / lb.scale;
      d.x0 = std::clamp(d.x0, 0.f, (float)f.width); d.x1 = std::clamp(d.x1, 0.f, (float)f.width);
      d.y0 = std::clamp(d.y0, 0.f, (float)f.height); d.y1 = std::clamp(d.y1, 0.f, (float)f.height);
      if (d.w() > 4 && d.h() > 4) raw.push_back(d);
    }
    // Cap candidates before O(n^2) NMS (audit MEDIUM-7): keep top 512 by conf.
    if (raw.size() > 512) {
      std::nth_element(raw.begin(), raw.begin() + 512, raw.end(),
                       [](const detection& a, const detection& b) { return a.confidence > b.confidence; });
      raw.resize(512);
    }
    out = apply_nms(std::move(raw), nms_snapshot_);
  } catch (const std::exception& e) {
    degraded_ = true;  // audit M5: inference exceptions are degradation too
    int n = ++p_->err_count;
    if (n <= 3 || n % 100 == 0)
      std::cerr << "[detector] WARNING inference error: " << e.what() << "\n";
    out.clear();
  }
  last_ms_ = std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - t0).count();
  return out;
}
#else
#include <thread>
#endif

namespace {
class null_detector : public detector {
 public:
  std::vector<detection> detect(const frame&) override { return {}; }
  const char* name() const override { return "none"; }
  bool degraded() const override { return true; }  // audit M5: blind is degraded
};
}  // namespace

std::unique_ptr<detector> make_detector(const config& cfg, bool sim_mode) {
  if (sim_mode) return std::make_unique<simulated_detector>();
#if SIGNALEYE_HAS_ONNX
  try {
    auto d = std::make_unique<yolo_onnx_detector>(cfg);
    if (d->ok()) return d;
  } catch (const std::exception& e) {
    std::cerr << "[detector] WARNING construction failed: " << e.what() << "\n";  // audit L3
  }
  std::cerr << "[detector] falling back to no-detector (check model path " << cfg.model_path << ")\n";
#else
  (void)cfg;
  std::cerr << "[detector] ONNX Runtime not built in - no real detector. See tools/fetch_deps.*\n";
#endif
  return std::make_unique<null_detector>();
}

}  // namespace signaleye
