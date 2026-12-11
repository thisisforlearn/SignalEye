/*
 * SignalEye - ESP32-CAM firmware (AI-Thinker, OV2640)
 * -----------------------------------------------------
 * Single-file Arduino sketch (ESP32 Arduino core 2.x / 3.x).
 *
 * What this firmware does:
 *   - MJPEG camera stream + still capture (for the mini-PC vision/AI side)
 *   - Drives a 2-phase traffic signal through a 5V relay module.
 *       RELAY-LOGIC mode (default): IN1=NS_EN IN2=NS_SEL IN3=EW_EN
 *       IN4=EW_SEL IN5=buzzer - colours encoded via NC/NO contacts.
 *   - Accepts remote light commands from the mini-PC over HTTP
 *   - Safety interlocks in firmware (never green/yellow both ways,
 *     mandatory minimum yellow before green->red, all-red at boot)
 *   - Heartbeat watchdog: if the mini-PC stops sending commands/heartbeats
 *     for > 4 s, falls back to a fixed-time LOCAL AUTO cycle on its own
 *   - Buzzer output (relay channel 7) with steady + emergency patterns
 *
 * What this firmware does NOT do:
 *   - No modem / A7670C handling. The 4G modem is wired to the mini-PC's
 *     serial port and is driven entirely by the mini-PC software.
 *     (The LM2596 buck converter that powers the modem at ~3.9 V is
 *     therefore not controlled or configured by this sketch.)
 *   - No AI/vision inference. Frames are streamed to the mini-PC; it
 *     decides the light state and sends it back via POST /light.
 *
 * HTTP API (all on port 80, single httpd server):
 *   GET  /            tiny status page (links + live state via fetch)
 *   GET  /stream      multipart MJPEG stream
 *   GET  /capture     single JPEG still
 *   POST /light       set lights (GET returns 405). Params (query, form, JSON):
 *                       ns=G|Y|R  ew=G|Y|R  hb=1 (heartbeat only)
 *                     e.g. POST /light  ns=G&ew=R
 *                     e.g. POST /light  {"ns":"G","ew":"R"}
 *   POST /heartbeat     refresh heartbeat (POST-only; re-sends must use /light state)
 *   GET  /state       JSON state snapshot (see buildStateJsonLocked())
 *   POST /buzzer      ?on=1|0  steady on/off (on=0 cancels pattern)
 *                     ?pattern=emergency  200/200ms, auto-expires after 5 s
 *                     ?pattern=off        stop pattern (then use on=)
 *   Optional token: if SIGNALEYE_API_TOKEN is set, /light /heartbeat /buzzer
 *   require header X-SignalEye-Token. Busy mutex returns 503, not 200.
 *
 * Build/flash: see firmware/README.md.
 */

// ============================================================================
// 1. CONFIGURATION - EDIT THESE
// ============================================================================

// --- WiFi credentials -------------------------------------------------------
// PREFERRED: create wifi_config.h next to this sketch (git-ignored, never
// commit real credentials) containing:
//   #pragma once
//   #define WIFI_SSID "your-ssid"
//   #define WIFI_PASSWORD "your-password"
//   #define SIGNALEYE_API_TOKEN "optional-shared-secret"   // may be omitted
#if defined(__has_include) && __has_include("wifi_config.h")
#include "wifi_config.h"
#endif
#ifndef WIFI_SSID
#define WIFI_SSID       "YOUR_SSID"        // TODO: 2.4 GHz SSID (no 5 GHz radio)
#endif
#ifndef WIFI_PASSWORD
#define WIFI_PASSWORD   "YOUR_WIFI_PASSWORD"
#endif
// Optional shared secret: when non-empty, /light /heartbeat /buzzer require
// header X-SignalEye-Token: <value>. Set the same value in the mini-PC
// config (lights.esp32_token). Empty = open LAN (demo default).
#ifndef SIGNALEYE_API_TOKEN
#define SIGNALEYE_API_TOKEN ""
#endif

// --- Optional static IP (uncomment to use; normally leave commented) --------
// #define USE_STATIC_IP 1
// #define STATIC_IP_ADDR   IPAddress(192, 168, 1, 50)
// #define STATIC_GATEWAY   IPAddress(192, 168, 1, 1)
// #define STATIC_SUBNET    IPAddress(255, 255, 255, 0)
// #define STATIC_DNS       IPAddress(192, 168, 1, 1)

// --- Relay drive mode -------------------------------------------------------
// 2 = RELAY-LOGIC mode (DEFAULT, audit fix): 4 relay channels encode both
//     signal groups via NC/NO contacts (see firmware README wiring diagram):
//       IN1=NS enable  IN2=NS select(G/Y)  IN3=EW enable  IN4=EW select
//       IN5=buzzer     IN6..8 spare
//     Uses only PSRAM-safe pins 12/13/14/15 + GPIO4, needs NO extra hardware,
//     and is all-red at boot (enable relays off => red via NC contacts).
// 0 = DIRECT mode: one GPIO per lamp relay (12,13,14,15,16,17 + buzzer on 4).
//     NOTE: GPIO16/17 conflict with PSRAM on genuine AI-Thinker boards;
//     pins are only driven AFTER camera init in this mode, and the camera
//     may still be unstable on some clones - bench-test before trusting it.
// 1 = 74HC595 shift-register mode: 3 GPIOs drive everything (Q0..Q4 logic
//     map as in mode 2). Use if you add a 74HC595 chip later.
#define RELAY_MODE_DIRECT 0
#define RELAY_MODE_SHIFT  1
#define RELAY_MODE_LOGIC  2
#ifndef RELAY_DRIVE_MODE
#define RELAY_DRIVE_MODE RELAY_MODE_LOGIC
#endif
#if defined(RELAY_VIA_SHIFT_REGISTER) && RELAY_VIA_SHIFT_REGISTER
#undef RELAY_DRIVE_MODE
#define RELAY_DRIVE_MODE RELAY_MODE_SHIFT
#endif

// --- Relay pins: RELAY-LOGIC mode (default) ---------------------------------
// GPIO12 is a strapping pin: it must be LOW at reset (3.3 V flash). Use an
// external PULL-DOWN (10k to GND) on the GPIO12 relay input - never a pull-up
// (HIGH at reset selects 1.8 V flash and the board will not boot: audit C1).
// Firmware drives outputs HIGH (relays off) immediately in setup(); the
// pull-down only governs the ROM-bootloader window.
#define PIN_NS_EN       12
#define PIN_NS_SEL      13
#define PIN_EW_EN       14
#define PIN_EW_SEL      15
#define PIN_BUZZER      4    // relay IN5 input (onboard LED flashes too, harmless)

// --- Relay pins: DIRECT mode -------------------------------------------------
// GPIO16/GPIO17 may be PSRAM-conflicted (see mode note above).
#define PIN_NS_RED      12
#define PIN_NS_YELLOW   13
#define PIN_NS_GREEN    14
#define PIN_EW_RED      15
#define PIN_EW_YELLOW   16
#define PIN_EW_GREEN    17
// (PIN_BUZZER above drives relay IN7 in direct mode)

// --- Relay pins: SHIFT-REGISTER mode -----------------------------------------
// 74HC595: SER -> 12, SRCLK -> 14, RCLK -> 15. Q0=NS_EN Q1=NS_SEL Q2=EW_EN
// Q3=EW_SEL Q4=BUZZER (MSBFIRST: bit0 shifted last lands on Q0 - audit C2).
#define PIN_SR_SER      12
#define PIN_SR_SCLK     14
#define PIN_SR_RCLK     15

// Relay module is ACTIVE-LOW: writing LOW energises the relay (lamp ON).
#define RELAY_ON        LOW
#define RELAY_OFF       HIGH

// --- Timing (milliseconds) --------------------------------------------------
#define HB_TIMEOUT_MS        4000UL  // heartbeat watchdog -> LOCAL AUTO
#define MIN_YELLOW_MS        2000UL  // enforced yellow before green->red
#define BUZZER_PATTERN_MS    200UL   // emergency beep half-period

// Fixed-time LOCAL AUTO cycle durations (sum = 26 s):
#define AUTO_NS_GREEN_MS     10000UL
#define AUTO_NS_YELLOW_MS    2000UL
#define AUTO_ALLRED_MS       1000UL
#define AUTO_EW_GREEN_MS     10000UL
#define AUTO_EW_YELLOW_MS    2000UL

// ============================================================================
// 2. INCLUDES
// ============================================================================
#include <Arduino.h>
#include <WiFi.h>
#include <atomic>
#include <cstring>
#include <esp_camera.h>
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_idf_version.h"   // for SCCB field-name compat (core 2.x vs 3.x)
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

// AI-Thinker ESP32-CAM camera pin map (OV2640)
#define PWDN_GPIO_NUM   32
#define RESET_GPIO_NUM  -1
#define XCLK_GPIO_NUM    0
#define SIOD_GPIO_NUM   26
#define SIOC_GPIO_NUM   27
#define Y9_GPIO_NUM     35
#define Y8_GPIO_NUM     34
#define Y7_GPIO_NUM     39
#define Y6_GPIO_NUM     36
#define Y5_GPIO_NUM     21
#define Y4_GPIO_NUM     19
#define Y3_GPIO_NUM     18
#define Y2_GPIO_NUM      5
#define VSYNC_GPIO_NUM  25
#define HREF_GPIO_NUM   23
#define PCLK_GPIO_NUM   22

static const char *TAG = "signaleye";

// ============================================================================
// 3. STATE
// ============================================================================
// One httpd task serves requests while loop() runs timers; both touch the
// state below, so every access is serialised with g_stateMutex.
enum Color : uint8_t { COLOR_RED = 0, COLOR_YELLOW = 1, COLOR_GREEN = 2 };
enum Mode  : uint8_t { MODE_REMOTE = 0, MODE_AUTO = 1 };

static SemaphoreHandle_t g_stateMutex = nullptr;

static volatile Color curNS = COLOR_RED;   // what is actually lit now
static volatile Color curEW = COLOR_RED;
static Color pendNS = COLOR_RED;           // target waiting for yellow to finish
static Color pendEW = COLOR_RED;
static bool  hasPending = false;
static unsigned long yellowUntilMs = 0;
static bool  pendAllRed = false;               // pending target is in its all-red clearance stage
static unsigned long allRedUntilMs = 0;
#define ALLRED_CLEARANCE_MS 1000UL

static volatile uint8_t mode = MODE_REMOTE;
static unsigned long bootMs = 0;
static unsigned long lastHeartbeatMs = 0;

// Buzzer (relay channel: IN5 in logic/shift mode, IN7 in direct mode)
static bool buzzerSteadyOn = false;        // steady on/off level
static bool buzzerPatternEmergency = false;
static bool buzzerOutOn = false;           // level currently being driven
static unsigned long buzzerNextToggleMs = 0;
static unsigned long buzzerPatternUntilMs = 0;  // firmware-side pattern deadline (audit H2)
#define BUZZER_PATTERN_MAX_MS 5000UL

// LOCAL AUTO cycle
struct AutoStep { Color ns; Color ew; unsigned long durationMs; };
static const AutoStep AUTO_STEPS[] = {
  {COLOR_GREEN,  COLOR_RED,    AUTO_NS_GREEN_MS},
  {COLOR_YELLOW, COLOR_RED,    AUTO_NS_YELLOW_MS},
  {COLOR_RED,    COLOR_RED,    AUTO_ALLRED_MS},
  {COLOR_RED,    COLOR_GREEN,  AUTO_EW_GREEN_MS},
  {COLOR_RED,    COLOR_YELLOW, AUTO_EW_YELLOW_MS},
  {COLOR_RED,    COLOR_RED,    AUTO_ALLRED_MS},
};
static const uint8_t AUTO_STEP_COUNT = 6;
static uint8_t autoStep = 0;
static unsigned long autoStepStartMs = 0;

// ============================================================================
// 4. SMALL HELPERS
// ============================================================================
// True once `now` has reached `deadline`; safe across millis() wraparound.
static bool timeReached(unsigned long now, unsigned long deadline) {
  return (long)(now - deadline) >= 0;
}

static char colorChar(Color c) {
  return (c == COLOR_GREEN) ? 'G' : (c == COLOR_YELLOW) ? 'Y' : 'R';
}

static const char *modeName(uint8_t m) {
  return (m == MODE_AUTO) ? "AUTO" : "REMOTE";
}

// ============================================================================
// 5. RELAY OUTPUT ABSTRACTION
// ============================================================================
// setRelays()/setBuzzer() are the ONLY functions that touch output pins.
// Channel maps per mode:
//   LOGIC (default): IN1=NS_EN IN2=NS_SEL IN3=EW_EN IN4=EW_SEL IN5=BUZZER
//                    Per group: EN on + SEL on = Green, EN on + SEL off =
//                    Yellow (SEL NC contact), EN off = Red (EN NC contact).
//   DIRECT: IN1..IN6 = NS R/Y/G + EW R/Y/G, IN7=BUZZER.
//   SHIFT:  Q0..Q4 wired exactly like LOGIC channels IN1..IN5.

static bool directPinsReady = false;  // DIRECT mode: GPIO16/17 after camera init (audit M1)

static void writeOutputsLocked() {
  // Defensive interlock: never drive both approaches non-red at once,
  // even if a caller (bug, future edit) asks for it. Both-red is safe,
  // and the cached state is rewritten to match (audit L6).
  Color ns = curNS, ew = curEW;
  if (ns != COLOR_RED && ew != COLOR_RED) { ns = COLOR_RED; ew = COLOR_RED; curNS = ns; curEW = ew; }

  bool bz = buzzerOutOn;
#if RELAY_DRIVE_MODE == RELAY_MODE_SHIFT
  // 74HC595 with MSBFIRST: bit7 shifts first (ends at Q7), bit0 last (Q0).
  // Relay energise = Q LOW (active-low inputs) => invert the packed bits.
  bool nsEn = (ns != COLOR_RED), nsSel = (ns == COLOR_GREEN);
  bool ewEn = (ew != COLOR_RED), ewSel = (ew == COLOR_GREEN);
  uint8_t bits = 0;
  if (nsEn)  bits |= (1 << 0);
  if (nsSel) bits |= (1 << 1);
  if (ewEn)  bits |= (1 << 2);
  if (ewSel) bits |= (1 << 3);
  if (bz)    bits |= (1 << 4);
  bits = (uint8_t)~bits;                    // invert: 1 = relay OFF
  digitalWrite(PIN_SR_RCLK, LOW);
  shiftOut(PIN_SR_SER, PIN_SR_SCLK, MSBFIRST, bits);
  digitalWrite(PIN_SR_RCLK, HIGH);          // latch
#elif RELAY_DRIVE_MODE == RELAY_MODE_LOGIC
  bool nsEn = (ns != COLOR_RED), nsSel = (ns == COLOR_GREEN);
  bool ewEn = (ew != COLOR_RED), ewSel = (ew == COLOR_GREEN);
  digitalWrite(PIN_NS_EN,  nsEn  ? RELAY_ON : RELAY_OFF);
  digitalWrite(PIN_NS_SEL, nsSel ? RELAY_ON : RELAY_OFF);
  digitalWrite(PIN_EW_EN,  ewEn  ? RELAY_ON : RELAY_OFF);
  digitalWrite(PIN_EW_SEL, ewSel ? RELAY_ON : RELAY_OFF);
  digitalWrite(PIN_BUZZER, bz    ? RELAY_ON : RELAY_OFF);
#else  // DIRECT
  bool nsR = (ns == COLOR_RED),    nsY = (ns == COLOR_YELLOW), nsG = (ns == COLOR_GREEN);
  bool ewR = (ew == COLOR_RED),    ewY = (ew == COLOR_YELLOW), ewG = (ew == COLOR_GREEN);
  digitalWrite(PIN_NS_RED,    nsR ? RELAY_ON : RELAY_OFF);
  digitalWrite(PIN_NS_YELLOW, nsY ? RELAY_ON : RELAY_OFF);
  digitalWrite(PIN_NS_GREEN,  nsG ? RELAY_ON : RELAY_OFF);
  digitalWrite(PIN_EW_RED,    ewR ? RELAY_ON : RELAY_OFF);
  if (directPinsReady) {  // GPIO16/17 untouched until after camera init (audit M1)
    digitalWrite(PIN_EW_YELLOW, ewY ? RELAY_ON : RELAY_OFF);
    digitalWrite(PIN_EW_GREEN,  ewG ? RELAY_ON : RELAY_OFF);
  }
  digitalWrite(PIN_BUZZER,    bz  ? RELAY_ON : RELAY_OFF);
#endif
}

// Set the lit colours. Caller validates conflicts first (requestStateInternal);
// this function additionally enforces the both-red fallback as a last resort.
static void setRelays(Color ns, Color ew) {
  curNS = ns;
  curEW = ew;
  writeOutputsLocked();
}

static void setBuzzerOutput(bool on) {
  if (buzzerOutOn == on) return;      // avoid needless 74HC595 re-latches
  buzzerOutOn = on;
  writeOutputsLocked();
}

// Initialise output pins and immediately light ALL RED. Called first thing
// in setup(). GPIO12 note: external PULL-DOWN only (strapping) - see config.
// In DIRECT mode GPIO16/17 (PSRAM-contended) are deliberately NOT touched
// here; initDirectDeferredPins() enables them AFTER camera init (audit C3).
static void initOutputsSafe() {
  curNS = COLOR_RED;
  curEW = COLOR_RED;
  buzzerOutOn = false;
#if RELAY_DRIVE_MODE == RELAY_MODE_SHIFT
  digitalWrite(PIN_SR_SER, HIGH);
  digitalWrite(PIN_SR_SCLK, HIGH);
  digitalWrite(PIN_SR_RCLK, HIGH);
  pinMode(PIN_SR_SER, OUTPUT);
  pinMode(PIN_SR_SCLK, OUTPUT);
  pinMode(PIN_SR_RCLK, OUTPUT);
#elif RELAY_DRIVE_MODE == RELAY_MODE_LOGIC
  const int pins[] = {PIN_NS_EN, PIN_NS_SEL, PIN_EW_EN, PIN_EW_SEL, PIN_BUZZER};
  for (int p : pins) { digitalWrite(p, RELAY_OFF); pinMode(p, OUTPUT); }
#else  // DIRECT (deferred: EW_YELLOW/EW_GREEN)
  const int pins[] = {PIN_NS_RED, PIN_NS_YELLOW, PIN_NS_GREEN, PIN_EW_RED, PIN_BUZZER};
  for (int p : pins) { digitalWrite(p, RELAY_OFF); pinMode(p, OUTPUT); }
#endif
  writeOutputsLocked();               // ALL RED on, everything else off
}

#if RELAY_DRIVE_MODE == RELAY_MODE_DIRECT
// DIRECT mode only: enable GPIO16/17 AFTER esp_camera_init() so PSRAM
// enumeration during camera init is not corrupted by relay levels.
static void initDirectDeferredPins() {
  digitalWrite(PIN_EW_YELLOW, RELAY_OFF);
  pinMode(PIN_EW_YELLOW, OUTPUT);
  digitalWrite(PIN_EW_GREEN, RELAY_OFF);
  pinMode(PIN_EW_GREEN, OUTPUT);
  directPinsReady = true;
  writeOutputsLocked();
}
#endif

// ============================================================================
// 6. LIGHT STATE MACHINE (call with g_stateMutex held)
// ============================================================================
// Invariants enforced here, regardless of what a remote command asks for:
//   1. NS and EW are never simultaneously non-red (conflicting commands
//      are dropped to all-red, i.e. the non-red request is ignored).
//   2. Green -> red never happens directly: MIN_YELLOW_MS of yellow is
//      inserted first (pend* holds the final target until then).
//   3. Yellow-phase lights: while a yellow is being served the other
//      approach is forced red.
static void requestStateInternal(Color targetNS, Color targetEW, unsigned long now) {
  // (1) Conflict check.
  if (targetNS != COLOR_RED && targetEW != COLOR_RED) {
    targetNS = COLOR_RED;
    targetEW = COLOR_RED;
  }
  // All-red clearance in progress: retarget only, never jump it (audit M4).
  if (hasPending && pendAllRed && !timeReached(now, allRedUntilMs)) {
    pendNS = targetNS;
    pendEW = targetEW;
    return;
  }

  bool needYellowNS = (curNS == COLOR_GREEN && targetNS == COLOR_RED);
  bool needYellowEW = (curEW == COLOR_GREEN && targetEW == COLOR_RED);
  // A yellow already being served must run to its deadline (audit M1):
  // a repeat/new command during yellow updates the pend target but must
  // NOT jump early to green/red.
  bool servingYellow = (curNS == COLOR_YELLOW || curEW == COLOR_YELLOW) &&
                       !timeReached(now, yellowUntilMs);

  if (needYellowNS || needYellowEW) {
    // (2)+(3): serve yellow on the finishing approach, red everywhere else.
    pendNS = targetNS;
    pendEW = targetEW;
    hasPending = true;
    pendAllRed = false;
    yellowUntilMs = now + MIN_YELLOW_MS;
    Color interNS = needYellowNS ? COLOR_YELLOW : COLOR_RED;
    Color interEW = needYellowEW ? COLOR_YELLOW : COLOR_RED;
    setRelays(interNS, interEW);
  } else if (servingYellow) {
    pendNS = targetNS;
    pendEW = targetEW;
    hasPending = true;  // applied by loop() when yellowUntilMs is reached
    setRelays(curNS, curEW);
  } else {
    hasPending = false;
    pendAllRed = false;
    if (targetNS == COLOR_YELLOW || targetEW == COLOR_YELLOW)
      yellowUntilMs = now + MIN_YELLOW_MS;  // entering yellow starts its clock
    setRelays(targetNS, targetEW);
  }
}

// Refresh heartbeat; if we were in AUTO fail-safe, return to REMOTE and
// immediately go all-red (yellow-inserted if needed) until the mini-PC
// sends its first fresh command - never leave a stale AUTO green running
// under remote control.
static void refreshHeartbeatInternal(unsigned long now) {
  lastHeartbeatMs = now;
  if (mode == MODE_AUTO) {
    mode = MODE_REMOTE;
    requestStateInternal(COLOR_RED, COLOR_RED, now);
    // NOTE: no Serial print here - this runs under g_stateMutex (audit M2).
    // The mini-PC re-sends full /light state on heartbeat, so the junction
    // re-syncs to the correct colours instead of sticking all-red (audit H1).
  }
}

// Enter LOCAL AUTO fail-safe: start the fixed-time cycle at NS green.
static void enterAutoInternal(unsigned long now) {
  mode = MODE_AUTO;
  autoStep = 0;
  autoStepStartMs = now;
  requestStateInternal(AUTO_STEPS[0].ns, AUTO_STEPS[0].ew, now);
}

// ============================================================================
// 7. CAMERA INIT (standard AI-Thinker / RandomNerdTutorials pattern)
// ============================================================================
static bool initCamera() {
  camera_config_t config;
  config.ledc_channel = LEDC_CHANNEL_0;
  config.ledc_timer = LEDC_TIMER_0;
  config.pin_d0 = Y2_GPIO_NUM;
  config.pin_d1 = Y3_GPIO_NUM;
  config.pin_d2 = Y4_GPIO_NUM;
  config.pin_d3 = Y5_GPIO_NUM;
  config.pin_d4 = Y6_GPIO_NUM;
  config.pin_d5 = Y7_GPIO_NUM;
  config.pin_d6 = Y8_GPIO_NUM;
  config.pin_d7 = Y9_GPIO_NUM;
  config.pin_xclk = XCLK_GPIO_NUM;
  config.pin_pclk = PCLK_GPIO_NUM;
  config.pin_vsync = VSYNC_GPIO_NUM;
  config.pin_href = HREF_GPIO_NUM;
#if ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(5, 0, 0)
  config.pin_sccb_sda = SIOD_GPIO_NUM;   // Arduino core 3.x (IDF 5.x)
  config.pin_sccb_scl = SIOC_GPIO_NUM;
#else
  config.pin_sscb_sda = SIOD_GPIO_NUM;   // Arduino core 2.x (IDF 4.x)
  config.pin_sscb_scl = SIOC_GPIO_NUM;
#endif
  config.pin_pwdn = PWDN_GPIO_NUM;
  config.pin_reset = RESET_GPIO_NUM;
  config.xclk_freq_hz = 20000000;
  config.pixel_format = PIXEL_FORMAT_JPEG;

  // PSRAM-aware frame size / buffer count (standard example behaviour):
  // SVGA + double buffer when PSRAM is present, VGA + single buffer else.
  if (psramFound()) {
    config.frame_size = FRAMESIZE_SVGA;
    config.fb_location = CAMERA_FB_IN_PSRAM;
    config.fb_count = 2;
  } else {
    config.frame_size = FRAMESIZE_VGA;
    config.fb_location = CAMERA_FB_IN_DRAM;
    config.fb_count = 1;
  }
  config.jpeg_quality = 12;                       // 0-63, lower = better
  config.grab_mode = CAMERA_GRAB_WHEN_EMPTY;

  esp_err_t err = esp_camera_init(&config);
  if (err != ESP_OK) {
    ESP_LOGE(TAG, "Camera init failed: 0x%x", (int)err);
    return false;
  }
  return true;
}

// ============================================================================
// 8. WIFI (non-blocking: setup never waits; loop() drives reconnects)
// ============================================================================
// Boot no longer blocks up to 20 s in connect (audit M6): outputs are safe,
// the camera and HTTP server start immediately, lights enter LOCAL AUTO if
// no heartbeat arrives, and WiFi connects/reconnects from loop().
static unsigned long lastWifiTryMs = 0;
static bool wifiWasConnected = false;

static void wifiKick(unsigned long now) {
  WiFi.mode(WIFI_STA);
#if defined(USE_STATIC_IP)
  if (!WiFi.config(STATIC_IP_ADDR, STATIC_GATEWAY, STATIC_SUBNET, STATIC_DNS)) {
    ESP_LOGW(TAG, "Static IP config failed, falling back to DHCP");
  }
#endif
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  lastWifiTryMs = now;
}

// Called from loop() (outside the state mutex). Retries every 15 s and logs
// only on connect/disconnect transitions (audit H4).
static void wifiServiceLimited(unsigned long now) {
  bool connected = (WiFi.status() == WL_CONNECTED);
  if (connected && !wifiWasConnected) {
    wifiWasConnected = true;
    Serial.printf("[signaleye] WiFi connected, IP = %s RSSI = %d dBm\n",
                  WiFi.localIP().toString().c_str(), (int)WiFi.RSSI());
  } else if (!connected && wifiWasConnected) {
    wifiWasConnected = false;
    Serial.println("[signaleye] WiFi lost - retrying in background (lights continue in AUTO)");
  }
  if (!connected && (now - lastWifiTryMs) >= 15000UL) {  // audit M5: slow APs get time to associate+DHCP
    WiFi.disconnect();
    WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
    lastWifiTryMs = now;
  }
}

// ============================================================================
// 9. HTTP HANDLERS (single httpd server on port 80)
// ============================================================================
static const char *STREAM_CONTENT_TYPE = "multipart/x-mixed-replace;boundary=partition";
static const char *STREAM_BOUNDARY = "\015\n--partition\015\n";
static const char *STREAM_PART = "Content-Type: image/jpeg\r\nContent-Length: %u\r\n\r\n";

static String buildStateJsonLocked() {
  long rssi = (WiFi.status() == WL_CONNECTED) ? (long)WiFi.RSSI() : 0;
  unsigned long uptime = (millis() - bootMs) / 1000UL;
  String s;
  s.reserve(160);
  s += "{\"ns\":\"";  s += colorChar(curNS);
  s += "\",\"ew\":\""; s += colorChar(curEW);
  s += "\",\"mode\":\""; s += modeName(mode);
  s += "\",\"last_hb_ms\":"; s += String((long)(millis() - lastHeartbeatMs));
  s += ",\"uptime_s\":"; s += String((long)uptime);
  s += ",\"rssi\":"; s += String(rssi);
  s += ",\"pending\":"; s += hasPending ? "1" : "0";
  s += ",\"buzzer\":"; s += buzzerOutOn ? "1" : "0";
  s += "}";
  return s;
}

// --- parameter parser ---------------------------------------------------------
// Accepts query / form body (ns=G&ew=R&hb=1) and JSON ({"ns":"G","ew":"R"}).
// Proper segment parsing (audit M4): split on &, then first = or : inside a
// segment, compare WHOLE keys. Values may be quoted.
struct ParsedParams {
  bool hasNS = false, hasEW = false, hasHB = false, hasOn = false;
  Color ns = COLOR_RED, ew = COLOR_RED;
  long onVal = -1;
  long durMs = 5000;
  bool hasDur = false;
  bool mentionsPattern = false, patternEmergency = false;
};

static Color parseColorVal(const String &v) {
  return (v == "G" || v == "g") ? COLOR_GREEN : (v == "Y" || v == "y") ? COLOR_YELLOW : COLOR_RED;
}

static ParsedParams parseParams(const char *text) {
  ParsedParams out;
  String s(text);
  int start = 0;
  while (start <= (int)s.length()) {
    int end = start;
    while (end < (int)s.length() && s[end] != '&' && s[end] != '\n' && s[end] != ',' && s[end] != ';') end++;
    String seg = s.substring(start, end);
    seg.trim();
    if (seg.length() > 0) {
      int sep = -1;
      for (int i = 0; i < (int)seg.length(); i++) {
        if (seg[i] == '=' || seg[i] == ':') { sep = i; break; }
      }
      String key = (sep >= 0) ? seg.substring(0, sep) : seg;
      String val = (sep >= 0) ? seg.substring(sep + 1) : String("");
      key.trim(); val.trim();
      // Strip JSON surface characters ({, }, ") from both ends (audit H1):
      // {"ns":"G"} segments arrive as {"ns":"G" and "ew":"R"}.
      while (key.length() && (key[0] == '{' || key[0] == '"' || key[0] == ' ')) key = key.substring(1);
      while (key.length() && (key[key.length() - 1] == '"' || key[key.length() - 1] == '}')) key = key.substring(0, key.length() - 1);
      while (val.length() && (val[0] == '"' || val[0] == ' ')) val = val.substring(1);
      while (val.length() && (val[val.length() - 1] == '"' || val[val.length() - 1] == '}' || val[val.length() - 1] == ' ')) val = val.substring(0, val.length() - 1);
      key.trim(); val.trim();
      if (key == "ns") { out.hasNS = true; out.ns = parseColorVal(val); }
      else if (key == "ew") { out.hasEW = true; out.ew = parseColorVal(val); }
      else if (key == "hb") { out.hasHB = true; }
      else if (key == "on") { out.hasOn = true; out.onVal = (val == "1" || val == "true") ? 1 : 0; }
      else if (key == "pattern") {
        out.mentionsPattern = true;
        out.patternEmergency = (val.indexOf("emergency") >= 0);
      }
      else if (key == "dur") {
        out.hasDur = true;
        long v = 0; bool any = false;
        for (int i = 0; i < (int)val.length() && val[i] >= '0' && val[i] <= '9'; i++) { v = v * 10 + (val[i] - '0'); any = true; }
        if (any) out.durMs = v;
      }
    }
    if (end >= (int)s.length()) break;
    start = end + 1;
  }
  return out;
}

// Collect request parameters into one buffer: URL query + POST body.
// Always drains the full body (audit M3) so keep-alive stays in sync.
static size_t collectParams(httpd_req_t *req, char *buf, size_t bufLen) {
  size_t used = 0;
  buf[0] = '\0';
  char query[160];
  if (httpd_req_get_url_query_str(req, query, sizeof(query)) == ESP_OK) {
    size_t n = strlen(query);
    if (n >= bufLen) n = bufLen - 1;
    memcpy(buf, query, n);
    used = n;
    if (used + 1 < bufLen) buf[used++] = '\n';
  }
  int remaining = (int)req->content_len;
  char scratch[64];
  while (remaining > 0) {
    bool room = (used + 1 < bufLen);
    int want = room ? (int)min((size_t)remaining, bufLen - 1 - used) : (int)sizeof(scratch);
    int got = httpd_req_recv(req, room ? (buf + used) : scratch, want);
    if (got <= 0) break;
    if (room) used += got;
    remaining -= got;
  }
  buf[used] = '\0';
  return used;
}

// Optional shared-secret gate (audit H5/M9/M3): empty token = open to
// non-browser clients (demo default), BUT any request carrying an Origin
// header (i.e. a browser - form POSTs and fetches always send Origin, the
// mini-PC never does) must present a valid token even when the configured
// token is empty -> fail closed. That kills drive-by form-POST CSRF (audit
// H2) for the default config; with a token set it is enforced for everyone.
// Token sources: X-SignalEye-Token header, or ?tk=<token> query (stream img).
static bool ctEqual(const char *a, const char *b) {
  size_t na = strlen(a), nb = strlen(b);
  size_t n = na > nb ? na : nb;
  unsigned diff = (unsigned)(na ^ nb);
  for (size_t i = 0; i < n; i++) {
    unsigned char ca = i < na ? (unsigned char)a[i] : 0;
    unsigned char cb = i < nb ? (unsigned char)b[i] : 0;
    diff |= (unsigned)(ca ^ cb);
  }
  return diff == 0;
}
static bool tokenOk(httpd_req_t *req) {
  char hdr[160];
  bool hasTokenCfg = SIGNALEYE_API_TOKEN[0] != '\0';
  bool provided = false;
  if (httpd_req_get_hdr_value_str(req, "X-SignalEye-Token", hdr, sizeof(hdr)) == ESP_OK) provided = true;
  else {
    char q[192];
    if (httpd_req_get_url_query_str(req, q, sizeof(q)) == ESP_OK) {
      const char *tk = strstr(q, "tk=");
      if (tk) { strlcpy(hdr, tk + 3, sizeof(hdr)); char *amp = strchr(hdr, '&'); if (amp) *amp = '\0'; provided = true; }
    }
  }
  if (hasTokenCfg) return provided && ctEqual(hdr, SIGNALEYE_API_TOKEN);
  size_t olen = 0;
  if (httpd_req_get_hdr_value_len(req, "Origin", &olen) == ESP_OK && olen > 0) {
    // Browser-originated request (any length - audit NEW-1 long-Origin
    // bypass) with no token configured: refuse. Browsers always send Origin
    // on POST; the mini-PC never does.
    return false;
  }
  return true;
}

static esp_err_t sendJson(httpd_req_t *req, const String &json) {
  httpd_resp_set_type(req, "application/json");
  return httpd_resp_sendstr(req, json.c_str());
}
static esp_err_t sendBusy(httpd_req_t *req) {
  httpd_resp_set_status(req, "503 Service Unavailable");
  return sendJson(req, "{\"ok\":false,\"error\":\"busy\"}");
}
static esp_err_t sendUnauthorized(httpd_req_t *req) {
  httpd_resp_set_status(req, "401 Unauthorized");
  return sendJson(req, "{\"ok\":false,\"error\":\"token required\"}");
}

// --- GET / : tiny status page ------------------------------------------------
static esp_err_t index_handler(httpd_req_t *req) {
  static const char *HTML = R"rawliteral(
<!DOCTYPE html><html><head><meta charset="utf-8">
<title>SignalEye ESP32-CAM</title>
<meta name="viewport" content="width=device-width, initial-scale=1">
<style>body{font-family:sans-serif;background:#111;color:#eee;text-align:center}
img{max-width:100%}pre{background:#222;padding:8px;display:inline-block;text-align:left}</style>
</head><body>
<h2>SignalEye ESP32-CAM</h2>
<img src="/stream">
<p><a href="/capture" style="color:#8cf">/capture (still)</a></p>
<pre id="state">loading state...</pre>
<script>
async function poll(){try{let r=await fetch('/state');document.getElementById('state').textContent=await r.text();}
catch(e){document.getElementById('state').textContent='ERR: '+e;}}
setInterval(poll,1000);poll();
</script>
</body></html>
)rawliteral";
  httpd_resp_set_type(req, "text/html");
  return httpd_resp_sendstr(req, HTML);
}

// --- GET /stream : MJPEG (single client at a time, audit M5) -----------------
static std::atomic<bool> streamActive{false};
static esp_err_t stream_handler(httpd_req_t *req) {
  if (!tokenOk(req)) return sendUnauthorized(req);
  if (streamActive.exchange(true)) {
    httpd_resp_set_status(req, "503 Service Unavailable");
    return httpd_resp_sendstr(req, "stream busy (one viewer at a time)");
  }
  camera_fb_t *fb = nullptr;
  esp_err_t res = httpd_resp_set_type(req, STREAM_CONTENT_TYPE);
  if (res != ESP_OK) { streamActive = false; return res; }
  while (true) {
    fb = esp_camera_fb_get();
    if (!fb) {
      ESP_LOGE(TAG, "stream: camera capture failed");
      res = ESP_FAIL;
      break;
    }
    char partBuf[64];
    size_t hlen = snprintf(partBuf, sizeof(partBuf), STREAM_PART, (unsigned int)fb->len);
    res = httpd_resp_send_chunk(req, STREAM_BOUNDARY, strlen(STREAM_BOUNDARY));
    if (res == ESP_OK) res = httpd_resp_send_chunk(req, partBuf, hlen);
    if (res == ESP_OK) res = httpd_resp_send_chunk(req, (const char *)fb->buf, fb->len);
    esp_camera_fb_return(fb);
    fb = nullptr;
    if (res != ESP_OK) break;             // client disconnected
  }
  streamActive = false;
  return res;
}

// --- GET /capture : one JPEG -------------------------------------------------
static esp_err_t capture_handler(httpd_req_t *req) {
  if (!tokenOk(req)) return sendUnauthorized(req);  // gated when a token is configured (audit M3)
  camera_fb_t *fb = esp_camera_fb_get();
  if (!fb) {
    httpd_resp_send_500(req);
    return ESP_FAIL;
  }
  httpd_resp_set_type(req, "image/jpeg");
  httpd_resp_set_hdr(req, "Content-Disposition", "inline; filename=capture.jpg");
  char ts[32];
  snprintf(ts, sizeof(ts), "%lu", (unsigned long)millis());
  httpd_resp_set_hdr(req, "X-Timestamp", ts);
  esp_err_t res = httpd_resp_send(req, (const char *)fb->buf, fb->len);
  esp_camera_fb_return(fb);
  return res;
}

// --- GET /state : JSON snapshot ----------------------------------------------
static esp_err_t state_handler(httpd_req_t *req) {
  String json;
  if (g_stateMutex && xSemaphoreTake(g_stateMutex, pdMS_TO_TICKS(500)) == pdTRUE) {
    json = buildStateJsonLocked();
    xSemaphoreGive(g_stateMutex);
  } else {
    return sendBusy(req);  // audit L3: busy is 503, not a 200 error payload
  }
  return sendJson(req, json);
}

// --- POST /light : remote light command + heartbeat (POST-only, audit H5) ----
static esp_err_t light_handler(httpd_req_t *req) {
  char params[256];
  collectParams(req, params, sizeof(params));  // drain FIRST (audit M2: 401 path must not desync)
  if (!tokenOk(req)) return sendUnauthorized(req);
  ParsedParams pp = parseParams(params);

  if (!pp.hasNS && !pp.hasEW && !pp.hasHB) {
    httpd_resp_set_status(req, "400 Bad Request");
    return sendJson(req, "{\"ok\":false,\"error\":\"ns/ew/hb required\"}");  // audit L1
  }
  String json;
  if (g_stateMutex == nullptr ||
      xSemaphoreTake(g_stateMutex, pdMS_TO_TICKS(500)) != pdTRUE) {
    return sendBusy(req);  // audit H3: dropped command is NOT a 200 success
  }
  unsigned long now = millis();
  // Every valid command refreshes the heartbeat watchdog.
  refreshHeartbeatInternal(now);
  if (pp.hasNS || pp.hasEW) {
    // A side that was not mentioned defaults to RED (safe choice):
    // swapping phases always sends both sides explicitly.
    Color wantNS = pp.hasNS ? pp.ns : COLOR_RED;
    Color wantEW = pp.hasEW ? pp.ew : COLOR_RED;
    requestStateInternal(wantNS, wantEW, now);
  }
  json = buildStateJsonLocked();
  xSemaphoreGive(g_stateMutex);

  String resp = "{\"ok\":true," + json.substring(1);  // merge ok + state fields
  return sendJson(req, resp);
}

// --- POST /heartbeat : watchdog refresh only --------------------------------
static esp_err_t heartbeat_handler(httpd_req_t *req) {
  char params[128];
  collectParams(req, params, sizeof(params));   // drain first (audit M2)
  if (!tokenOk(req)) return sendUnauthorized(req);
  (void)params;
  String json;
  if (g_stateMutex && xSemaphoreTake(g_stateMutex, pdMS_TO_TICKS(500)) == pdTRUE) {
    refreshHeartbeatInternal(millis());
    json = buildStateJsonLocked();
    xSemaphoreGive(g_stateMutex);
  } else {
    return sendBusy(req);
  }
  String resp = "{\"ok\":true," + json.substring(1);
  return sendJson(req, resp);
}

// --- POST /buzzer : steady level or emergency pattern (POST-only) ------------
static esp_err_t buzzer_handler(httpd_req_t *req) {
  char params[256];
  collectParams(req, params, sizeof(params));  // drain first (audit M2)
  if (!tokenOk(req)) return sendUnauthorized(req);
  ParsedParams pp = parseParams(params);

  String json;
  if (g_stateMutex == nullptr ||
      xSemaphoreTake(g_stateMutex, pdMS_TO_TICKS(500)) != pdTRUE) {
    return sendBusy(req);
  }
  unsigned long now = millis();
  if (pp.patternEmergency) {
    buzzerPatternEmergency = true;
    buzzerSteadyOn = true;
    buzzerNextToggleMs = now + BUZZER_PATTERN_MS;
    buzzerPatternUntilMs = now + (pp.hasDur ? (unsigned long)std::min<long>(std::max<long>(pp.durMs, 200), (long)BUZZER_PATTERN_MAX_MS)
                                            : BUZZER_PATTERN_MAX_MS);  // firmware-side deadline (audit H2)
    setBuzzerOutput(true);
  } else {
    if (pp.mentionsPattern) buzzerPatternEmergency = false;
    if (pp.hasOn) {
      buzzerSteadyOn = (pp.onVal != 0);
      if (pp.onVal == 0) buzzerPatternEmergency = false;  // audit L2: on=0 cancels pattern
      if (pp.onVal == 1 && buzzerPatternEmergency) buzzerPatternEmergency = false;  // audit L3
      if (!buzzerPatternEmergency) setBuzzerOutput(buzzerSteadyOn);
    }
    if (!pp.hasOn && pp.mentionsPattern) {
      buzzerSteadyOn = false;         // bare pattern=off silences the buzzer
      setBuzzerOutput(false);
    }
  }
  json = buildStateJsonLocked();
  xSemaphoreGive(g_stateMutex);
  String resp = "{\"ok\":true," + json.substring(1);
  return sendJson(req, resp);
}

// GET on POST-only endpoints -> explicit 405 (audit H5: no GET actuation,
// no wildcard CORS anywhere; a web page can no longer <img>-drive lights).
static esp_err_t methodNotAllowed_handler(httpd_req_t *req) {
  httpd_resp_set_status(req, "405 Method Not Allowed");
  return sendJson(req, "{\"ok\":false,\"error\":\"POST required\"}");
}

// ============================================================================
// 10. HTTP SERVER START  (everything on httpd, port 80 -- the known-good
//     pattern from Espressif's camera_web_server; no second web server,
//     no external async library, no ArduinoJson dependency)
// ============================================================================
static httpd_handle_t startWebServer() {
  httpd_config_t config = HTTPD_DEFAULT_CONFIG();
  config.max_uri_handlers = 16;   // default 8 is too few for our routes

  httpd_handle_t server = nullptr;
  if (httpd_start(&server, &config) != ESP_OK) {
    ESP_LOGE(TAG, "httpd_start failed");
    return nullptr;
  }
  int regFailures = 0;
  auto reg = [&](const char *uri, httpd_method_t method, esp_err_t (*h)(httpd_req_t *)) {
    httpd_uri_t u = {};
    u.uri = uri;
    u.method = method;
    u.handler = h;
    u.user_ctx = nullptr;
    esp_err_t e = httpd_register_uri_handler(server, &u);
    if (e != ESP_OK) { regFailures++; ESP_LOGE(TAG, "register %s failed: %d", uri, (int)e); }  // audit L1
  };
  reg("/", HTTPD_GET, index_handler);
  reg("/stream", HTTPD_GET, stream_handler);
  reg("/capture", HTTPD_GET, capture_handler);
  reg("/state", HTTPD_GET, state_handler);
  reg("/light", HTTPD_POST, light_handler);
  reg("/light", HTTPD_GET, methodNotAllowed_handler);
  reg("/heartbeat", HTTPD_POST, heartbeat_handler);
  reg("/buzzer", HTTPD_POST, buzzer_handler);
  reg("/buzzer", HTTPD_GET, methodNotAllowed_handler);
  if (regFailures > 0) {
    ESP_LOGE(TAG, "%d handler registrations failed - not serving", regFailures);
    httpd_stop(server);
    return nullptr;
  }

  // Optional mDNS (uncomment if you want http://signaleye.local):
  // #include <ESPmDNS.h>  -- at top of file, then in setup() after WiFi:
  //   if (MDNS.begin("signaleye")) Serial.println("[signaleye] mDNS: http://signaleye.local");
  return server;
}

// ============================================================================
// 11. SETUP
// ============================================================================
void setup() {
  bootMs = millis();
  lastHeartbeatMs = bootMs;

  // (a) SAFE OUTPUTS FIRST -- before Serial, WiFi, camera, server.
  //     The junction shows all-red from the first moment of power-on.
  initOutputsSafe();

  Serial.begin(115200);
  delay(50);
  Serial.println();
  Serial.println("[signaleye] boot: outputs initialised (ALL RED)");

#if RELAY_DRIVE_MODE == RELAY_MODE_SHIFT
  Serial.println("[signaleye] relay drive mode: 74HC595 shift register (logic map)");
#elif RELAY_DRIVE_MODE == RELAY_MODE_LOGIC
  Serial.println("[signaleye] relay drive mode: relay-logic (default, PSRAM-safe)");
#else
  Serial.println("[signaleye] relay drive mode: direct GPIO (PSRAM-pin caution)");
#endif

  g_stateMutex = xSemaphoreCreateMutex();

  // (b) Camera. If it fails we still run the lights (fail-safe AUTO cycle
  //     works without video); only /stream and /capture will fail.
  if (!initCamera()) {
    Serial.println("[signaleye] WARNING: camera init failed; lights still run");
  } else {
    Serial.println("[signaleye] camera OK (OV2640, JPEG)");
  }

  // (c) DIRECT mode only: GPIO16/17 become outputs only AFTER camera init.
#if RELAY_DRIVE_MODE == RELAY_MODE_DIRECT
  initDirectDeferredPins();
#endif

  // (d) WiFi: non-blocking kick only. Connection/reconnect happens in loop();
  //     the junction enters LOCAL AUTO after the heartbeat timeout if the
  //     mini-PC cannot reach us yet - never a 20 s dead boot (audit M6).
  wifiKick(bootMs);

  // (e) Optional mDNS - uncomment (see note in startWebServer):
  // if (MDNS.begin("signaleye")) Serial.println("[signaleye] mDNS up");

  // (f) HTTP server
  if (startWebServer() != nullptr) {
    Serial.println("[signaleye] HTTP server listening on port 80");
  }
}

// ============================================================================
// 12. LOOP -- timers only, never blocks the camera/httpd tasks
// ============================================================================
// NOTE on the ESP32 task watchdog: this sketch does not subscribe loop() to
// the TWDT (the Arduino-ESP32 core pre-subscribes its own loopTask; audit L5
// wording fix). The /stream handler legitimately blocks for the lifetime of
// a client connection, and loop() only does millisecond bookkeeping; the
// real safety watchdog for the junction is the heartbeat->AUTO logic below.
// (See README "Watchdog" note. If you subscribe esp_task_wdt later, keep
// every wait/iteration in loop() short.)
void loop() {
  unsigned long now = millis();
  wifiServiceLimited(now);  // outside the state mutex: WiFi stack + Serial

  if (g_stateMutex && xSemaphoreTake(g_stateMutex, pdMS_TO_TICKS(10)) == pdTRUE) {
    // -- heartbeat watchdog -> LOCAL AUTO ----------------------------------
    if (mode == MODE_REMOTE && (now - lastHeartbeatMs) > HB_TIMEOUT_MS) {
      enterAutoInternal(now);
    }

    // -- LOCAL AUTO fixed-time cycle ----------------------------------------
    if (mode == MODE_AUTO) {
      const AutoStep &step = AUTO_STEPS[autoStep];
      if ((now - autoStepStartMs) >= step.durationMs) {
        autoStep = (uint8_t)((autoStep + 1) % AUTO_STEP_COUNT);
        autoStepStartMs = now;
        requestStateInternal(AUTO_STEPS[autoStep].ns, AUTO_STEPS[autoStep].ew, now);
      }
    }

    // -- pending target after yellow + all-red clearance ----------------------
    // Audit M4: remote swaps get yellow (2s) -> ALL-RED (1s) -> target green,
    // never yellow -> conflicting green directly.
    if (hasPending && !pendAllRed && timeReached(now, yellowUntilMs)) {
      setRelays(COLOR_RED, COLOR_RED);
      pendAllRed = true;
      allRedUntilMs = now + ALLRED_CLEARANCE_MS;
    } else if (hasPending && pendAllRed && timeReached(now, allRedUntilMs)) {
      Color tNS = pendNS, tEW = pendEW;
      hasPending = false;
      pendAllRed = false;
      if (tNS == COLOR_YELLOW || tEW == COLOR_YELLOW)
        yellowUntilMs = now + MIN_YELLOW_MS;  // applied yellow gets its own clock (audit NEW-4)
      setRelays(tNS, tEW);
      if (mode == MODE_AUTO && tNS == AUTO_STEPS[autoStep].ns &&
          tEW == AUTO_STEPS[autoStep].ew) {
        autoStepStartMs = now;
      }
    }

    // -- buzzer emergency pattern (non-blocking, millis()-based) ------------
    // Firmware-side deadline (audit H2): a dead mini-PC can never leave the
    // pattern relay toggling forever.
    if (buzzerPatternEmergency && timeReached(now, buzzerPatternUntilMs)) {
      buzzerPatternEmergency = false;
      buzzerSteadyOn = false;
      setBuzzerOutput(false);
    } else if (buzzerPatternEmergency && timeReached(now, buzzerNextToggleMs)) {
      buzzerNextToggleMs = now + BUZZER_PATTERN_MS;
      setBuzzerOutput(!buzzerOutOn);
    }

    xSemaphoreGive(g_stateMutex);
  }

  delay(5);   // tiny yield only; no long delay() anywhere in loop()
}


