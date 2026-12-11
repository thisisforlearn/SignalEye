# SignalEye — ESP32-CAM Firmware

Firmware for the AI-Thinker ESP32-CAM that (a) streams OV2640 video to the
mini-PC and (b) drives the 2-phase signal heads through the 5 V relay module.
Everything is on one HTTP server (port 80) in a single Arduino sketch:
`esp32cam/signaleye_esp32cam.ino` (standard Espressif `httpd` pattern, no
extra libraries, no ArduinoJson).

> The A7670C 4G modem is **not** handled by this firmware. It connects to the
> mini-PC over serial; the LM2596 buck set to ~3.9 V powers the modem only.

> **Audit-fixed defaults (v2):** the sketch now defaults to **relay-logic
> wiring** (mode 2, §3.1) — PSRAM-safe pins only, no extra hardware, all-red
> at boot. Two earlier defects are fixed and must not be reintroduced:
> (1) GPIO12 must be pulled **DOWN**, never up (strapping pin — HIGH at reset
> selects 1.8 V flash and the board will not boot); (2) the 74HC595 mode now
> uses `MSBFIRST` (LSBFIRST reversed every channel onto the wrong relay).

---

## 1. Hardware used

| Item | Role |
|---|---|
| ESP32-CAM (AI-Thinker, OV2640) | Camera stream + relay control logic |
| ESP32-CAM-MB programmer | Flashing only (not wired during operation) |
| 8-channel 5 V relay module | Switches the 12 V bulbs (§3.1) |
| 12 V, 3 A adapter | Bulb rail (fused, §3.3) |
| 5 V, 3 A adapter | ESP32-CAM 5 V pin + relay logic/coils |
| LM2596 buck (~3.9 V) | **Modem only** (mini-PC side). Not this sketch |
| 5 V active buzzer | Relay-driven (§3.1) |
| Zero-PCB (perfboard), jumpers, wire | Soldered permanent wiring stage after breadboard tests |
| Bulbs: Red ×4, Yellow ×4, Green ×4 (12 V) | Two heads per approach: NS pair + EW pair |

**No new hardware required** for the default mode. A 74HC595 is optional (§3.4).

---

## 2. Fresh-clone checklist (edit before flashing)

Preferred: create `wifi_config.h` next to the sketch (**git-ignored** — never
commit real credentials):

```cpp
#pragma once
#define WIFI_SSID       "your-2ghz-ssid"
#define WIFI_PASSWORD   "your-password"
// optional shared secret (same value as mini-PC config lights.esp32_token):
// #define SIGNALEYE_API_TOKEN "pick-a-long-random-string"
```

Without that file the sketch falls back to `YOUR_SSID`/`YOUR_WIFI_PASSWORD`
placeholders. Relay mode is `#define RELAY_DRIVE_MODE` at the top of the sketch
(default `RELAY_MODE_LOGIC`); change pin defines there only.

---

## 3. Wiring

### 3.1 DEFAULT — relay-logic mode (2 relays per approach group)

Each approach group is encoded with **two SPDT relay channels**; bulbs are
wired through the NC/NO contacts so colours are mutually exclusive in hardware:

Per group (NS shown; EW identical):

```
12V+ ──> EN relay COM
         EN relay NC ────────────> Red bulb(s) +
         EN relay NO ──> SEL relay COM
                         SEL relay NO ──> Green bulb(s) +
                         SEL relay NC ──> Yellow bulb(s) +
All bulb − ──> 12V−
```

| EN | SEL | Result |
|---|---|---|
| off | any | **Red** (via EN NC contact) |
| on | on | **Green** (EN NO → SEL NO) |
| on | off | **Yellow** (EN NO → SEL NC) |

| Relay ch | Function | ESP32 GPIO | Contact wiring |
|---|---|---|---|
| IN1 | NS enable | GPIO12 (`PIN_NS_EN`) | COM←12V+, NC→NS red ×2, NO→IN2 COM |
| IN2 | NS select | GPIO13 (`PIN_NS_SEL`) | NO→NS green ×2, NC→NS yellow ×2 |
| IN3 | EW enable | GPIO14 (`PIN_EW_EN`) | COM←12V+, NC→EW red ×2, NO→IN4 COM |
| IN4 | EW select | GPIO15 (`PIN_EW_SEL`) | NO→EW green ×2, NC→EW yellow ×2 |
| IN5 | Buzzer | GPIO4 (`PIN_BUZZER`) | COM←5V, NO→buzzer +, buzzer −→GND |
| IN6–8 | Spare | — | Unconnected |

At boot every enable relay is off ⇒ **all red through the NC contacts** before
the sketch even runs. GPIO4 also drives the onboard flash LED (flashes with
the buzzer — harmless).

> **Per-pin pull resistors (audit H3 — one recipe everywhere):**
> - **IN1 / GPIO12 (NS enable): 10 kΩ pull-DOWN to GND only.** GPIO12 is a
>   strapping pin: it must be LOW at reset (3.3 V flash). Pulling it UP selects
>   1.8 V flash and the board will not boot. (During the brief ROM window the
>   enable input reads asserted-low; firmware drives all-red immediately after.)
> - **IN2–IN5 (NS_SEL, EW_EN, EW_SEL, buzzer): 10 kΩ pull-UP to 3V3** (HIGH =
>   relay off) so inputs never float during reset.
> - Never apply one blanket direction to all inputs.

### 3.2 ESP32-CAM ↔ relay module (logic mode, default)

```
GPIO12 (NS_EN)  --> IN1      GPIO14 (EW_EN)  --> IN3
GPIO13 (NS_SEL) --> IN2      GPIO15 (EW_SEL) --> IN4
GPIO4  (BUZZER) --> IN5
5V pin          --> relay VCC (logic side, §3.3)
GND             --> relay GND (logic side)
```

### 3.3 Power wiring & grounding (single correct diagram)

```
12V 3A ──┬── fuse 2A ──> relay COM1 + COM3 only (the two ENABLE relays in
         │               logic mode; SELECT-relay COMs are fed by the
         │               enable relays' NO contacts - see §3.1)
         └── 12V− ─────> all bulb returns
5V 3A ───┬──> ESP32-CAM 5V pin
         ├──> relay VCC  (logic/opto side)        JD-VCC jumper REMOVED
         ├──> relay JD-VCC (coil side, own 5V feed)
         └──> buzzer COM5 feed (5V, never 12V)
LM2596 ──(set 3.9V, measure first)──> A7670C modem ONLY (mini-PC side)
```

Grounds (audit-fixed, one statement everywhere): **JD-GND → 5V−** (coil side
needs a ground or coils never energise), **relay logic GND → ESP32-CAM GND**
(opto side reference), both ultimately returning to the single 5V adapter −.
12V− joins that same star point at exactly one place (or stays separate —
bulbs only need a complete 12V loop; join at one point for tidiness).
Do not bridge VCC↔JD-VCC (jumper removed) — that defeats the opto-isolation
that keeps relay-coil transients off the ESP32 supply. (Note: many boards
common the grounds internally despite the jumper; the wiring above is safe
either way.)

- ESP32-CAM must be powered from the 5V/3A adapter's 5V pin, not a weak USB
  port (brownout resets under camera load). Add 470–1000 µF across 5V/GND at
  the ESP32-CAM if you see resets.
- Set the LM2596 to 3.9 V with a multimeter **before** connecting the modem.

### 3.4 Alternative modes

- **Direct mode** (`RELAY_DRIVE_MODE RELAY_MODE_DIRECT`): IN1..IN6 = NS/EW
  R/Y/G one GPIO each (12,13,14,15,**16,17**), IN7 buzzer on GPIO4, bulbs NO
  contacts, COM←12V. ⚠ GPIO16/17 are PSRAM-contended on genuine AI-Thinker
  boards; firmware enables them only **after** camera init, but the camera
  may still misbehave on some clones — bench-test, and prefer logic mode.
- **Shift mode** (`RELAY_MODE_SHIFT`, needs one 74HC595): SER=GPIO12,
  SRCLK=GPIO14, RCLK=GPIO15; Q0..Q4 → IN1..IN5 with the **logic-mode** map
  above (MSBFIRST packing — bit0 lands on Q0). OE→GND, SRCLR→3V3.

---

## 4. Firmware behaviour summary

- **Boot safety:** outputs initialised first; junction shows **ALL RED** from
  power-on (logic mode: red via NC contacts even before code runs).
- **Interlock:** NS and EW never non-red simultaneously (firmware-enforced,
  conflicting commands drop to all-red).
- **Minimum yellow:** GREEN→RED inserts 2 s YELLOW first; a yellow already
  being served always runs to its deadline (repeat commands retarget the
  pending state, never truncate yellow).
- **Heartbeat watchdog:** every valid `/light` refreshes it. No heartbeat for
  **>4000 ms** in REMOTE ⇒ **LOCAL AUTO** fixed-time cycle
  `NS_G 10s → NS_Y 2s → ALL_RED 1s → EW_G 10s → EW_Y 2s → ALL_RED 1s`.
  The mini-PC heartbeat re-sends the **full `/light` state**, so resume
  re-syncs colours immediately (no stuck all-red).
- **Buzzer:** steady or emergency pattern (200/200 ms, non-blocking) with a
  **firmware-side 5 s auto-expiry**; `on=0` cancels a pattern.
- **WiFi:** non-blocking connect at boot; reconnect retries every 15 s from
  `loop()` (AP dropout no longer strands remote control forever).
- **Camera:** JPEG quality 12; SVGA+PSRAM double-buffer else VGA single.
  `/stream` allows **one viewer at a time** (extra viewers get 503).
- **Watchdog note:** this sketch does not subscribe `loop()` to the ESP task
  watchdog (the Arduino core pre-subscribes its own loopTask). The junction's
  safety watchdog is the heartbeat→AUTO logic above.

---

## 5. HTTP API (port 80)

| Endpoint | Method | Description |
|---|---|---|
| `/` | GET | Tiny status page |
| `/stream` | GET | MJPEG stream (single client) |
| `/capture` | GET | Single JPEG still |
| `/light` | **POST** | `ns=G\|Y\|R&ew=G\|Y\|R&hb=1` (query/form/JSON). GET→405. Missing side defaults RED. Busy→503. |
| `/heartbeat` | **POST** | Watchdog refresh only. GET→405 |
| `/state` | GET | JSON snapshot (busy→503) |
| `/buzzer` | **POST** | `on=1\|0` (0 cancels pattern); `pattern=emergency` (5 s max); `pattern=off`. GET→405 |

If `SIGNALEYE_API_TOKEN` is set, `/light`, `/heartbeat`, `/buzzer`, `/capture`
and `/stream` require header `X-SignalEye-Token: <value>` (or `?tk=<value>` on
`/stream`/`/capture` for `<img>` clients). `/state` is ungated (mirrors the
mini-PC's unauthenticated health surface; it exposes state/RSSI only).
State-changing endpoints are POST-only with **no wildcard CORS** — a web page
can no longer drive the junction with an `<img>` tag. Note POST-only alone
does not stop CSRF form POSTs from a malicious page you visit: with no token
configured, any request carrying a browser `Origin` header is refused
(firmware CSRF guard); non-browser clients (the mini-PC) send no Origin.
Set a long token for any non-bench install.

`/state` example: `{"ns":"G","ew":"R","mode":"REMOTE","last_hb_ms":123,"uptime_s":45,"rssi":-60,"pending":0,"buzzer":0}`

---

## 6. Flashing with the ESP32-CAM-MB programmer

1. Install the **ESP32 Arduino core** (Board Manager: `esp32 by Espressif`;
   upload speed 115200 is safest with the -MB board).
2. Create `wifi_config.h` (§2), open `esp32cam/signaleye_esp32cam.ino`.
3. Tools: Board = **AI Thinker ESP32-CAM**, Port = the -MB's COM port.
4. Wire the -MB: `5V→5V`, `GND→GND`, `TX→U0R (GPIO3)`, `RX→U0T (GPIO1)`.
5. **Download mode:** connect **GPIO0 to GND**, then tap reset/power-cycle.
6. Upload. Disconnect GPIO0 from GND, reset to run normally.
7. Serial Monitor at **115200** — look for the IP address line.
8. Remove the -MB for operation (powered operation supply is the 5V/3A adapter).

---

## 7. Test sequence (curl)

Replace `ESP` with the board IP. Windows PowerShell: use `curl.exe`.

```powershell
curl.exe http://ESP/state                                  # all red; AUTO after ~4 s idle
curl.exe -X POST "http://ESP/light?ns=G&ew=R&hb=1"         # NS green (logic-mode lamps check)
curl.exe -X POST "http://ESP/light" -d "ns=R&ew=G"         # NS yellow 2 s first, then EW green
curl.exe -X POST "http://ESP/light" -d "ns=G&ew=G"         # conflict -> all red, never dual green
curl.exe -X POST "http://ESP/light" -H "Content-Type: application/json" -d '{"ns":"G","ew":"R"}'  # JSON form bench test (audit H1)
curl.exe http://ESP/light                                  # GET -> 405
curl.exe -X POST "http://ESP/buzzer" -d "pattern=emergency"  # beeps; auto-stops after 5 s even if mini-PC dies
curl.exe -X POST "http://ESP/buzzer" -d "on=0"               # silence/cancel
# stop all commands for 5 s -> /state shows mode AUTO cycling; then resume:
curl.exe -X POST "http://ESP/light?ns=G&ew=R&hb=1"         # REMOTE again, colours re-synced at once
curl.exe -o still.jpg http://ESP/capture
```

Confirm: all-red at power-on before WiFi; full 2 s yellow on every
green→red; never dual non-red; logic-mode lamp colours match §3.1 table
(EN-off=red via NC!); AUTO resumes remote control without a power cycle.

---

## 8. Troubleshooting

| Symptom | Likely cause | Fix |
|---|---|---|
| Board won't boot at all | GPIO12 pulled UP (1.8V flash trap) or PSRAM pins driven (direct mode) | GPIO12: pull-DOWN 10k only. PSRAM: use default logic mode |
| Camera fails, lamps fine | Direct-mode GPIO16/17 into PSRAM | Switch to logic (default) or shift mode |
| Lamp colour wrong (e.g. yellow where green expected) | SEL relay NC/NO swapped | Swap SEL NO/NC bulb wires per §3.1 |
| Red never lights / red stuck on | EN relay wiring (NC contact) | Red is EN-NC: check COM←12V, NC→red bulbs |
| Relays click during reset | Floating inputs | Per-pin pulls fitted (IN1/GPIO12 pull-DOWN; IN2–IN5 pull-UP — see §3.1); firmware drives outputs immediately |
| Nothing lights, relays click | 12V rail/fuse/COM | Measure 12V at COM1 and COM3 (enable relays) |
| Buzzer silent | Buzzer on 12V or wrong COM (IN5) | COM5←5V, NO→buzzer+, −→GND |
| Brownout resets | Weak 5V/USB power | 5V/3A adapter on 5V pin; 470–1000µF across 5V/GND |
| Can't flash | GPIO0 not grounded at reset, TX/RX swapped | GPIO0→GND then reset; U0R↔TX U0T↔RX; 115200 |
| Stuck in AUTO | No heartbeat from mini-PC (or WiFi down) | /state shows mode; check mini-PC running + same 2.4GHz SSID; firmware auto-reconnects WiFi |
| Second browser tab gets 503 on /stream | Single-stream design (by design) | One viewer at a time |

---

*Verification note:* written/re-read for compile and API correctness and
audit-fixed (see header), but **not compiled with the Arduino-ESP32 toolchain
in this environment** (no ESP32 core here). First Arduino IDE build +
bench-test each relay channel/lamp colour before trusting the table.
