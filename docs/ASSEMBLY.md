# SignalEye — step-by-step assembly & setup

Copyright © 2026 Vaibhav. GPL-3.0-or-later.

You need (owner's parts list): ESP32-CAM (OV2640) ×1, ESP32-CAM-MB programmer
×1, zero-PCB (perfboard) ×1, jumper wires ×1 set, 5V active buzzer ×1,
8-channel 5V relay module ×1, 12V red/yellow/green bulbs + holders ×4 each,
12V 3A adapter, 5V 3A adapter, LM2596 buck ×1, A7670C 4G module (India-band
variant: B1/B3/B5/B8/B40) + active SIM, 2-core wire, breadboard, toy cars,
sunboard/cardboard base, black chart paper, white tape/marker, PVC pipe/pole.

Safety: bulbs/logic are 12V/5V/3.9V DC only. Fuse the 12V rail (~2A slow).
Measure every buck-converter output with a multimeter **before** connecting
anything. Keep relay wiring away from the modem antenna.

---

## Phase 0 — software first (no wiring)

1. Run the simulation and click through every dashboard control + scenario:
   `signaleye --source sim` → <http://127.0.0.1:8080>.
2. Verify: Normal/Queue produce **no** vehicle alerts; Red-light runner and
   Accident produce events with a JPEG still and an `.avi` clip in `evidence/`.
3. Copy `config.example.json` → `config.json`. Leave alert URLs empty for now.

## Phase 1 — road model

1. Cut/paint the base: black chart paper roads in a cross (leave margins),
   white tape centre dashes, edge lines, 4 stop lines, zebra crossings.
   Match the camera view you will use (overhead, whole intersection in frame).
2. Mount 4 signal heads at the corners (PVC pole): each head = red over
   yellow over green bulb in its holder, facing its approach.
3. Mount the ESP32-CAM on the PVC pole looking down at the whole junction.
   Slight tilt is fine; keep the full intersection + all 4 stop lines in frame.

## Phase 2 — power tree (do this before any signal wiring)

```
12V 3A adapter ─┬─ 12V rail (fused) ──> relay COM1 + COM3 ONLY (the two ENABLE
                │                      relays in logic mode; SELECT-relay COMs
                │                      are fed by the enable NO contacts - §Phase 3)
                └─ LM2596 buck ──set 3.9V──> A7670C VBAT (+1000µF cap at pins)
5V 3A adapter ──┬──> ESP32-CAM 5V pin
              ├──> relay VCC (logic side; JD-VCC jumper REMOVED)
              ├──> relay JD-VCC (coil side - REQUIRED feed, do not omit)
              └──> buzzer rail on COM5 (5V, never 12V)
GND: star point at the 5V adapter −: ESP32-CAM GND = relay logic GND = 5V− =
JD-GND (coil side needs its ground or coils never energise). 12V− joins the
same star at one point (or stays separate — bulbs only need their 12V loop).
With the JD-VCC jumper removed the two relay-board sides share only that
common ground reference; many boards common grounds internally anyway —
the wiring above is safe either way.
```

- Set the LM2596 to **3.9V with a multimeter, nothing connected**, then connect
  the modem. A7670C/SIM800L TX bursts sag weak rails — the dedicated buck +
  bulk capacitor is not optional.
- Remove the relay board's JD-VCC jumper: relay-coil side powered from the
  clean 5V rail, opto side from ESP32-CAM 5V (true isolation, no sag resets).
- If you have only one LM2596, use it for the modem (3.9V) as above and run
  ESP32-CAM + relays directly from the 5V/3A adapter (they are 5V devices).

## Phase 3 — ESP32-CAM firmware + relays

Full pin map, flashing and curl tests: [`../firmware/README.md`](../firmware/README.md).

**Default wiring = relay-logic mode** (no PSRAM-contended pins, no extra
hardware). Two relay channels per approach group encode the colours in the
relay contacts themselves (details + diagram in firmware/README §3.1):

| Relay channel | Function | ESP32-CAM GPIO |
|---|---|---|
| IN1 | NS enable (off ⇒ NS red via NC) | 12 |
| IN2 | NS select (on=green via NO, off=yellow via NC) | 13 |
| IN3 | EW enable | 14 |
| IN4 | EW select | 15 |
| IN5 | Buzzer (5V on COM5) | 4 |
| IN6–8 | Spare | — |

12V+ → IN1/IN3 COM; IN1 NC→NS red bulbs, IN1 NO→IN2 COM, IN2 NO→NS green,
IN2 NC→NS yellow (same pattern IN3/IN4 for EW); all bulb − → 12V−.

1. Flash `firmware/esp32cam/signaleye_esp32cam.ino` via the ESP32-CAM-MB
   (GPIO0→GND while resetting, per firmware README). Put Wi-Fi credentials in
   a local `wifi_config.h` (git-ignored — never edit real passwords into the
   tracked sketch); give the board a reserved/static IP.
2. ⚠ **GPIO12 gets a 10kΩ pull-DOWN to GND, never a pull-up** — GPIO12 is a
   strapping pin; HIGH at reset selects 1.8V flash and the board won't boot.
3. ⚠ Do **not** use GPIO16/17 (PSRAM-contended on genuine AI-Thinker boards)
   unless you deliberately choose the sketch's direct mode and bench-test it.
4. Test with curl (every endpoint in firmware/README.md §7). Confirm:
   `POST /light ns=G&ew=R` lights NS **green** (IN1+IN2 energised), all-red
   at boot, and — unplug Wi-Fi — lights keep cycling the fixed AUTO program
   after ~4s; restoring Wi-Fi resumes AI control without a power cycle.
5. **Zero-PCB stage:** once the breadboard version works, solder the relay
   interconnects, per-pin pull resistors and power distribution onto the perfboard.
   Keep 12V runs short/thick, logic runs away from the modem antenna.
   Re-test every endpoint + every lamp colour after soldering.

## Phase 4 — modem (A7670C → mini-PC)

1. Connect the A7670C to the mini-PC: use the module's USB-serial if your
   breakout provides it, else a USB-TTL adapter (3.3V logic; add a divider/
   level shifter on ESP32↔module links if you ever wire it to an MCU instead).
   Power it **only** from the 3.9V buck rail above.
2. Insert the Airtel/Vi/Jio SIM (data + SMS enabled). Note the assigned port
   (`COMx` on Windows, `/dev/ttyUSBx` on Linux).
3. In `config.json`: `alerts.gsm.port`, `alerts.sms_numbers` (your own/demo
   numbers, comma-separated), `alerts.gsm.http_post_url` (your relay URL that
   receives the JPEG POST and forwards it as e-mail), `alerts.gsm.apn` if your
   carrier needs one. **Never commit `config.json`.**

## Phase 5 — mini-PC engine config for your camera

1. `camera.source: "esp32"`, `camera.esp32_url: "http://<ESP32-CAM-IP>"`.
2. `lights.backend: "esp32"`, `lights.esp32_url` same IP.
3. Aim the camera, open the dashboard, and tune `zones` in `config.json` so
   the intersection box + stop lines overlay where the cars actually stop
   (`stop_ns`/`stop_ew` = distance from centre to each stop line;
   `stop_margin` ≈ 0.02 beyond it). This one calibration decides red-light
   accuracy — creep to the line must not fire (verified in Phase 0).
4. `detector.ort_threads`: leave 0 (auto) on the mini-PC; if inference feels
   slow, raise `infer_every_frames` to 4–5 before lowering model size.
5. Optional plate OCR: place a recognition-only PP-OCR English mobile_rec
   ONNX at `models/plate_rec.onnx` and its charset (one symbol per CTC index,
   blank excluded) as the first line of `models/plate_charset.txt`. Without
   these files SignalEye still saves plate crops as evidence.

## Phase 6 — end-to-end acceptance test (in order)

1. `signaleye --source esp32` starts; dashboard shows live ESP32 frames with
   boxes, NS/EW heads match the physical bulbs.
2. Kill Wi-Fi mid-run: bulbs continue the fixed AUTO cycle (firmware watchdog).
   Restore Wi-Fi: AI control resumes after the next heartbeat.
3. Push a toy car through on red: dashboard event + JPEG + ~5s clip in
   `evidence/`, buzzer sounds, configured webhook/SMS/email-API/SMS fire.
4. Stage a collision in the middle: ACCIDENT event with photo (no alert for
   normal queues or cars creeping to the line — re-check Phase 0 behaviour
   with real toy cars; small/far cars may need `detector.confidence` ≈ 0.30
   and a closer/overhead camera).
5. Unplug the mini-PC: lights keep cycling safely. Done — SignalEye is live.

## Troubleshooting (short list)

- ESP32-CAM resets/brown-outs → power it from the 5V/3A adapter directly,
  never a weak USB/FTDI port; shorten/thicken the 5V leads.
- Relays chatter at boot → per-pin resistors: IN1/GPIO12 = pull-DOWN 10k only
  (never up — strapping pin); IN2–IN5 inputs = pull-UP 10k to 3V3 (HIGH=off).
  Never apply one blanket direction to all inputs. Check active-low wiring.
- Modem drops off network during alerts → check 3.9V at the pins under TX
  load and the bulk capacitor; the modem must not share the relay 5V rail.
- No detections on toy cars → closer overhead camera, `confidence` 0.30,
  inference input is 640 by default; COCO cars usually fire on toy cars at
  demo distance, but expect to tune for your exact toys/lighting.
- False red-light events → re-calibrate `zones.stop_*`/`stop_margin` to where
  your cars actually stop (Phase 5.3), keep `red_conf` ≥ 0.45.
