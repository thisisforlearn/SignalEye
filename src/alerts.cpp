// SignalEye - Copyright (C) 2026 Vaibhav
// SPDX-License-Identifier: GPL-3.0-or-later
#include "alerts.hpp"
#include <algorithm>
#include <chrono>
#include <cctype>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <json.hpp>
#include <httplib.h>
#include "util.hpp"

namespace signaleye {

std::string base64_encode(const std::vector<uint8_t>& data) {
  static const char* T = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string out;
  size_t i = 0;
  while (i + 3 <= data.size()) {
    uint32_t v = (data[i] << 16) | (data[i + 1] << 8) | data[i + 2];
    out += T[(v >> 18) & 63]; out += T[(v >> 12) & 63]; out += T[(v >> 6) & 63]; out += T[v & 63];
    i += 3;
  }
  size_t rem = data.size() - i;
  if (rem == 1) {
    uint32_t v = data[i] << 16;
    out += T[(v >> 18) & 63]; out += T[(v >> 12) & 63]; out += '='; out += '=';
  } else if (rem == 2) {
    uint32_t v = (data[i] << 16) | (data[i + 1] << 8);
    out += T[(v >> 18) & 63]; out += T[(v >> 12) & 63]; out += T[(v >> 6) & 63]; out += '=';
  }
  return out;
}

std::vector<uint8_t> read_file_bytes(const std::string& path) {
  // Uncapped legacy helper kept for internal use: delegate to the capped
  // reader with a generous ceiling so a sparse/huge file can never OOM (slice7 M1).
  return read_file_bytes_capped(path, 64u * 1024 * 1024);
}

std::vector<uint8_t> read_file_bytes_capped(const std::string& path, size_t cap) {
  // Single open, size from the same stream (audit LOW-5: no stat-then-reopen TOCTOU).
  std::ifstream in(path, std::ios::binary | std::ios::ate);
  if (!in) return {};
  std::streamoff n = in.tellg();
  if (n <= 0 || (size_t)n > cap) return {};
  in.seekg(0);
  std::vector<uint8_t> b((size_t)n);
  in.read((char*)b.data(), n);
  if (!in) return {};
  return b;
}

// ---------------- serial ----------------
#ifdef _WIN32
#include <windows.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <poll.h>
#include <termios.h>
#include <unistd.h>
#endif

serial_port::~serial_port() { close_port(); }
bool serial_port::is_open() const {
#ifdef _WIN32
  return handle_ != nullptr;
#else
  return fd_ >= 0;
#endif
}

bool serial_port::open_port(const std::string& name) {
  close_port();
#ifdef _WIN32
  std::string p = name.rfind("COM", 0) == 0 ? "\\\\.\\" + name : name;
  HANDLE h = CreateFileA(p.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
  if (h == INVALID_HANDLE_VALUE) return false;
  DCB dcb{}; dcb.DCBlength = sizeof(dcb);
  if (!GetCommState(h, &dcb)) { CloseHandle(h); return false; }
  dcb.BaudRate = CBR_115200; dcb.ByteSize = 8; dcb.Parity = NOPARITY; dcb.StopBits = ONESTOPBIT;
  dcb.fBinary = TRUE; dcb.fParity = FALSE;
  if (!SetCommState(h, &dcb)) { CloseHandle(h); return false; }
  COMMTIMEOUTS to{};
  to.ReadIntervalTimeout = 50; to.ReadTotalTimeoutConstant = 50;
  to.WriteTotalTimeoutMultiplier = 10; to.WriteTotalTimeoutConstant = 1000;
  SetCommTimeouts(h, &to);
  PurgeComm(h, PURGE_RXCLEAR | PURGE_TXCLEAR);
  handle_ = h;
  return true;
#else
  int fd = ::open(name.c_str(), O_RDWR | O_NOCTTY | O_NONBLOCK);
  if (fd < 0) return false;
  struct termios tio {};
  if (tcgetattr(fd, &tio) != 0) { ::close(fd); return false; }
  cfsetospeed(&tio, B115200); cfsetispeed(&tio, B115200);
  tio.c_cflag |= (CLOCAL | CREAD); tio.c_cflag &= ~PARENB; tio.c_cflag &= ~CSTOPB; tio.c_cflag &= ~CSIZE; tio.c_cflag |= CS8;
  tio.c_lflag &= ~(ECHO | ICANON | ISIG | IEXTEN);
  tio.c_iflag &= ~(IXON | ICRNL | BRKINT | ISTRIP);
  tio.c_oflag &= ~OPOST;
  tio.c_cc[VMIN] = 0; tio.c_cc[VTIME] = 1;
  if (tcsetattr(fd, TCSANOW, &tio) != 0) { ::close(fd); return false; }
  tcflush(fd, TCIOFLUSH);
  fd_ = fd;
  return true;
#endif
}
void serial_port::close_port() {
#ifdef _WIN32
  if (handle_) CloseHandle((HANDLE)handle_);
  handle_ = nullptr;
#else
  if (fd_ >= 0) ::close(fd_);
  fd_ = -1;
#endif
}
bool serial_port::write_str(const std::string& s) { return write_bytes((const uint8_t*)s.data(), s.size()); }
bool serial_port::write_bytes(const uint8_t* d, size_t n) {
#ifdef _WIN32
  if (!handle_) return false;
  size_t off = 0;
  while (off < n) {
    DWORD w = 0;
    if (!WriteFile((HANDLE)handle_, d + off, (DWORD)(n - off), &w, nullptr) || w == 0) return false;
    off += w;
  }
  return true;
#else
  if (fd_ < 0) return false;
  size_t off = 0;
  auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
  while (off < n) {
    ssize_t w = ::write(fd_, d + off, n - off);
    if (w > 0) { off += (size_t)w; continue; }
    if (w < 0 && (errno == EINTR)) {
      if (std::chrono::steady_clock::now() > deadline) return false;  // audit slice7 L6
      continue;
    }
    if (w < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
      if (std::chrono::steady_clock::now() > deadline) return false;
      struct pollfd pfd{fd_, POLLOUT, 0};
      poll(&pfd, 1, 200);
      continue;
    }
    return false;
  }
  return true;
#endif
}
std::string serial_port::read_for(int ms) {
  std::string acc;
  auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
  uint8_t buf[512];
  int consecutive_failures = 0;
  while (std::chrono::steady_clock::now() < deadline) {
    if (acc.size() > 64 * 1024) acc.erase(0, acc.size() - 32 * 1024);  // audit slice7 L2: bounded accumulation
#ifdef _WIN32
    if (!handle_) break;
    DWORD r = 0;
    if (!ReadFile((HANDLE)handle_, buf, sizeof(buf), &r, nullptr)) {
      if (++consecutive_failures > 20) break;  // persistent error (device gone): don't busy-spin (audit slice7 L5)
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
      continue;
    }
    consecutive_failures = 0;
    if (r > 0) acc.append((char*)buf, r);
#else
    if (fd_ < 0) break;
    ssize_t r = ::read(fd_, buf, sizeof(buf));
    if (r > 0) acc.append((char*)buf, (size_t)r);
    else usleep(10000);
#endif
  }
  return acc;
}
std::string serial_port::read_until(const std::vector<std::string>& tokens, int timeout_ms) {
  std::string acc;
  auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
  while (std::chrono::steady_clock::now() < deadline) {
    acc += read_for(100);
    for (auto& t : tokens) if (acc.find(t) != std::string::npos) return acc;
    if (acc.find("ERROR") != std::string::npos) return acc;
  }
  return acc;
}

// ---------------- dispatcher ----------------
alert_dispatcher::alert_dispatcher(const config& cfg) : cfg_(cfg) {
  th_ = std::thread([this] { worker(); });
}
alert_dispatcher::~alert_dispatcher() {
  {
    std::lock_guard<std::mutex> lk(m_);  // stop flag changes under the CV mutex (audit slice8 M)
    stop_deadline_ms_ = std::chrono::duration_cast<std::chrono::milliseconds>(
                            (std::chrono::steady_clock::now() + std::chrono::seconds(10)).time_since_epoch())
                            .count();
    stop_ = true;
  }
  cv_.notify_all();
  if (th_.joinable()) th_.join();
}
bool alert_dispatcher::any_channel_configured() const {
  return !cfg_.webhook_url.empty() || !cfg_.email_api_url.empty() || !cfg_.gsm_port.empty();
}
void alert_dispatcher::dispatch(const event_record& ev) {
  job j; j.ev = ev;
  {
    std::lock_guard<std::mutex> lk(m_);
    const size_t kMaxQueue = 64;
    if (q_.size() >= kMaxQueue) {
      q_.pop();
      dropped_count_++;
      std::cerr << "[alert] queue full - dropped oldest alert (dropped=" << dropped_count_.load() << ")\n";
    }
    q_.push(j);
  }
  cv_.notify_one();
}

static bool post_json_http(const util::http_url& u, const std::string& body,
                           const httplib::Headers& headers, const char* channel) {
  if (!u.ok) { std::cerr << "[alert] " << channel << ": invalid URL in config\n"; return false; }
  if (u.tls) {
    std::cerr << "[alert] " << channel << ": https:// refused - this build has no TLS and will NOT downgrade to plaintext. "
              << "Use http:// on a trusted LAN or put a TLS-terminating proxy in front.\n";
    return false;
  }
  httplib::Client cli(u.host, u.port);
  cli.set_connection_timeout(5, 0);
  cli.set_read_timeout(20, 0);
  auto res = cli.Post(u.path, headers, body, "application/json");
  if (res && res->status >= 200 && res->status < 300) return true;
  std::cerr << "[alert] " << channel << " failed: " << (res ? std::to_string(res->status) : std::string("no response")) << "\n";
  return false;
}

bool alert_dispatcher::send_webhook(const job& j, const std::vector<uint8_t>& img, const std::vector<uint8_t>& clip) {
  if (cfg_.webhook_url.empty()) return false;
  auto u = util::parse_http_url(cfg_.webhook_url);
  nlohmann::json body;
  body["source"] = "SignalEye";
  body["type"] = j.ev.type;
  body["time"] = j.ev.time_iso;
  body["description"] = j.ev.description;
  body["plate"] = j.ev.plate;
  body["confidence"] = j.ev.confidence;
  body["image_jpeg_base64"] = img.size() <= 2'000'000 ? base64_encode(img) : std::string();
  body["clip_avi_base64"] = clip.size() <= 4'000'000 ? base64_encode(clip) : std::string();
  return post_json_http(u, body.dump(), {}, "webhook");
}

bool alert_dispatcher::send_email_api(const job& j, const std::vector<uint8_t>& img) {
  if (cfg_.email_api_url.empty() || cfg_.email_to.empty()) return false;
  auto u = util::parse_http_url(cfg_.email_api_url);
  nlohmann::json body;
  body["to"] = cfg_.email_to;
  body["subject"] = "SignalEye " + j.ev.type + " alert";
  body["text"] = j.ev.description + " Plate: " + j.ev.plate;
  body["image_jpeg_base64"] = img.size() <= 2'000'000 ? base64_encode(img) : std::string();
  httplib::Headers h;
  if (!cfg_.email_api_key.empty()) h.emplace("X-API-Key", cfg_.email_api_key);
  return post_json_http(u, body.dump(), h, "email-api");
}

static bool valid_sms_number(const std::string& n) {
  if (n.empty() || n.size() > 16) return false;
  size_t i = n[0] == '+' ? 1 : 0;
  if (i == n.size()) return false;
  for (; i < n.size(); i++) if (!std::isdigit((unsigned char)n[i])) return false;
  return true;
}
static std::string sanitize_sms_text(std::string s) {
  for (char& c : s) if ((unsigned char)c < 0x20 || c == '\x7F') c = ' ';  // all C0 controls (audit L5)
  if (s.size() > 300) s.resize(300);
  return s;
}
static bool at_ok(const std::string& r) {
  // Line-anchored: some response LINE must be exactly "OK" (audit L8/LOW-2:
  // "BOOK"/"NOTOK" must not pass).
  size_t start = 0;
  while (start <= r.size()) {
    size_t nl = r.find('\n', start);
    std::string line = r.substr(start, nl == std::string::npos ? std::string::npos : nl - start);
    while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t')) line.pop_back();
    size_t b = line.find_first_not_of(" \t\r");
    if (b != std::string::npos && line.substr(b) == "OK") return true;
    if (nl == std::string::npos) break;
    start = nl + 1;
  }
  return false;
}
static bool at_safe_token(const std::string& s) {
  // For interpolation into AT commands: no quotes/CR/LF/controls (audit M8).
  for (unsigned char c : s) if (c == '"' || c < 0x20 || c == 0x7F) return false;
  return true;
}

bool alert_dispatcher::send_gsm(const job& j, const std::vector<uint8_t>& img) {
  if (cfg_.gsm_port.empty()) return false;
  serial_port sp;
  if (!sp.open_port(cfg_.gsm_port)) {
    std::cerr << "[alert] GSM serial open failed: " << cfg_.gsm_port << "\n";
    return false;
  }
  auto at = [&](const std::string& cmd, int timeout_ms = 3000) {
    sp.write_str(cmd + "\r\n");
    return sp.read_until({"OK", "ERROR", "DOWNLOAD"}, timeout_ms);
  };
  bool ok = false;
  if (!at_ok(at("AT"))) { std::cerr << "[alert] GSM: modem not responding to AT\n"; sp.close_port(); return false; }
  at("ATE0");
  // SMS: validate every step; abort the number if the '>' prompt never arrives.
  {
    std::string nums = cfg_.sms_numbers_csv;
    size_t pos = 0;
    while (pos <= nums.size()) {
      size_t comma = nums.find(',', pos);
      std::string num = nums.substr(pos, comma == std::string::npos ? std::string::npos : comma - pos);
      if (!num.empty()) {
        if (!valid_sms_number(num)) {
          std::cerr << "[alert] GSM: invalid SMS number skipped: " << num << "\n";
        } else {
          std::string msg = sanitize_sms_text("SignalEye " + j.ev.type + " at intersection. " + j.ev.description +
                                              (j.ev.plate.empty() ? std::string() : " Plate: " + j.ev.plate));
          if (!at_ok(at("AT+CMGF=1", 2000))) {
            std::cerr << "[alert] GSM: AT+CMGF=1 not accepted - skipping SMS to " << num << "\n";
            continue;
          }
          sp.write_str("AT+CMGS=\"" + num + "\"\r");
          std::string prompt = sp.read_until({">"}, 4000);
          std::string pt = prompt;
          while (!pt.empty() && (pt.back() == '\r' || pt.back() == '\n' || pt.back() == ' ')) pt.pop_back();
          if (pt.empty() || pt.back() != '>') {
            std::cerr << "[alert] GSM: no SMS prompt for " << num << " - aborted\n";
            uint8_t esc = 0x1B;
            sp.write_bytes(&esc, 1);
          } else {
            sp.write_str(msg);
            uint8_t ctrlz = 0x1A;
            sp.write_bytes(&ctrlz, 1);
            if (at_ok(sp.read_until({"OK", "ERROR"}, 8000))) ok = true;
          }
        }
      }
      if (comma == std::string::npos) break;
      pos = comma + 1;
    }
  }
  // HTTP POST of JPEG to relay (size-capped: modem links are slow/fragile).
  if (!img.empty() && !cfg_.gsm_http_url.empty()) {
    auto u = util::parse_http_url(cfg_.gsm_http_url);
    if (!u.ok || !at_safe_token(cfg_.gsm_http_url) || !at_safe_token(cfg_.gsm_apn)) {
      std::cerr << "[alert] GSM: invalid/unsafe http_post_url or apn in config - HTTP skipped\n";
    } else if (u.tls) {
      std::cerr << "[alert] GSM: https relay requires modem TLS support - skipped (use http relay/proxy)\n";
    } else if (img.size() > 200'000) {
      std::cerr << "[alert] GSM: image " << img.size() << " bytes too large for modem POST - SMS only\n";
    } else {
      bool http_ready = at_ok(at("AT+HTTPINIT", 5000));
      if (http_ready && !cfg_.gsm_apn.empty())
        http_ready = at_ok(at("AT+HTTPPARA=\"APN\",\"" + cfg_.gsm_apn + "\"", 3000));
      if (http_ready) http_ready = at_ok(at("AT+HTTPPARA=\"CID\",1", 3000));
      if (http_ready) http_ready = at_ok(at("AT+HTTPPARA=\"URL\",\"" + cfg_.gsm_http_url + "\"", 3000));
      if (http_ready) http_ready = at_ok(at("AT+HTTPPARA=\"CONTENT\",\"application/octet-stream\"", 3000));
      if (!http_ready) std::cerr << "[alert] GSM: HTTP setup step failed - POST skipped\n";
      char cmd[64];
      snprintf(cmd, sizeof(cmd), "AT+HTTPDATA=%zu,10000", img.size());
      std::string r = http_ready ? at(cmd, 5000) : std::string();
      if (r.find("DOWNLOAD") != std::string::npos) {
        sp.write_bytes(img.data(), img.size());
        sp.read_until({"OK", "ERROR"}, 10000);
        // Await the unsolicited +HTTPACTION result (audit M8): the immediate
        // OK ack arrives BEFORE the +HTTPACTION: 1,<status>,<len> line.
        sp.write_str("AT+HTTPACTION=1\r\n");
        std::string act = sp.read_until({"+HTTPACTION", "ERROR"}, 25000);
        auto colon = act.rfind("+HTTPACTION:");
        if (colon != std::string::npos) {
          std::string rest = act.substr(colon);
          auto c1 = rest.find(',');
          auto c2 = c1 == std::string::npos ? std::string::npos : rest.find(',', c1 + 1);
          if (c1 != std::string::npos && c2 != std::string::npos) {
            if (rest.substr(c1 + 1, c2 - c1 - 1) == "200") ok = true;
          }
        }
      }
      at("AT+HTTPTERM", 3000);
    }
  }
  sp.close_port();
  return ok;
}

void alert_dispatcher::worker() {
  while (true) {
    job j;
    {
      std::unique_lock<std::mutex> lk(m_);
      cv_.wait(lk, [&] { return stop_.load() || !q_.empty(); });
      if (q_.empty()) return;  // stopping AND drained (flush-on-shutdown, audit HIGH-4)
      if (stop_) {  // bounded drain (audit L4): drop the rest past the deadline
        long long now_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                               std::chrono::steady_clock::now().time_since_epoch())
                               .count();
        if (now_ms > stop_deadline_ms_.load()) {
          std::cerr << "[alert] shutdown drain deadline hit - dropping " << q_.size() << " queued alerts\n";
          dropped_count_ += (int)q_.size();
          while (!q_.empty()) q_.pop();
          return;
        }
      }
      j = q_.front(); q_.pop();
      in_flight_ = true;  // set UNDER lock (audit M2c: flush can't race the pop)
    }
    bool any = false;
    try {
      // Stat-first capped reads (audit M7): oversized evidence is omitted,
      // never truncated-then-sent (audit LOW).
      auto img = j.ev.image.empty() ? std::vector<uint8_t>{} : read_file_bytes_capped(j.ev.image, 2'000'000);
      auto clip = j.ev.clip.empty() ? std::vector<uint8_t>{} : read_file_bytes_capped(j.ev.clip, 4'000'000);
      any |= send_webhook(j, img, clip);
      if (!stop_) any |= send_email_api(j, img);  // abort remaining channels when shutting down
      if (!stop_) any |= send_gsm(j, img);
    } catch (const std::exception& e) {
      std::cerr << "[alert] exception: " << e.what() << "\n";
    }
    if (any) sent_count_++;
    std::cout << "[alert] event #" << j.ev.id << " " << j.ev.type
              << (any ? " -> delivered via >=1 channel" : " -> dashboard only (no channel configured/failed)") << "\n";
    {
      std::lock_guard<std::mutex> lk(m_);  // clear under lock, then notify (audit slice8 LOW / slice18 L1)
      in_flight_ = false;
      cv_.notify_all();
    }
  }
}

bool alert_dispatcher::flush(int timeout_ms) {
  auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
  std::unique_lock<std::mutex> lk(m_);
  return cv_.wait_until(lk, deadline, [&] { return q_.empty() && !in_flight_.load(); });
}

}  // namespace signaleye
