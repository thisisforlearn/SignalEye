# SignalEye

**AI-powered traffic light & intersection guardian** — an ESP32-CAM watches a
4-way toy intersection (or a real overhead view), a small C++ engine on a
CPU-only mini-PC tracks vehicles/pedestrians, adapts the red/yellow/green
timing to actual demand, and — only after an event is confirmed over multiple
frames — saves photo + 3–5 second clip evidence and alerts you by
webhook / email-API / 4G modem (A7670C SMS + photo POST) / dashboard + buzzer.

- Cars stopped at the line on red never trigger an alert (creep margin).
- A red-light runner is only reported when its front edge crosses the stop
  line under an established red. Yellow-committed vehicles are never reported.
- An "accident" requires two vehicles stopped **overlapping inside the
  intersection** for ≥1s — queued traffic cannot trigger it.
- Lights fail safe: if the camera, Wi-Fi or mini-PC dies, the ESP32 firmware
  keeps cycling a fixed-time program locally. It never shows conflicting greens.

Author: **Vaibhav**  
License: GNU GENERAL PUBLIC LICENSE Version 3, 29 June 2007 —
<https://www.gnu.org/licenses/gpl-3.0.en.html> (see `LICENSE`)

## Official places where the code is available

1. **GitHub** — https://github.com/thisisforlearn/SignalEye
   (profile: https://github.com/thisisforlearn) ← most up-to-date copy
2. **GitLab** — https://gitlab.com/neko-meow/SignalEye
   (profile: https://gitlab.com/neko-meow)
3. **E-mail request** — write to (in priority order):
   a. nekomeowpurr@proton.me
   b. nekosite@proton.me (backup)

Other official profiles of the author: Hugging Face
https://huggingface.co/neko-i-am-a-cat

## Contributing / commit rules

The code can be committed by using the official project links given in this
README, through:

1. GitHub.com
2. by e-mail — priority:
   a. nekomeowpurr@proton.me
   b. nekosite@proton.me (backup)

And if you want to give some suggestion for the project, you can e-mail your
suggestion to the addresses above.

All commits must credit the GitHub profile https://github.com/thisisforlearn .

## Try it in 1 minute (no hardware)

> **Recommended (inspect first):** download `install.ps1` (Windows) or
> `install.sh` (Linux), read it (it only writes inside `./SignalEye` in the
> current directory, verifies SHA-256, needs no admin/sudo), then run it.
> The one-liners below execute the installer from the `main` branch — the
> recommended path is to pin a release version instead:
> `$env:SIGNALEYE_VERSION='v1.0.0'; irm … | iex`.

Windows (PowerShell, from the folder where you want the project):

```powershell
irm https://raw.githubusercontent.com/thisisforlearn/SignalEye/main/install.ps1 | iex
cd SignalEye; .\signaleye.exe --source sim
```

Linux:

```bash
curl -fsSL https://raw.githubusercontent.com/thisisforlearn/SignalEye/main/install.sh | bash
cd SignalEye && ./signaleye --source sim
```

Then open <http://127.0.0.1:8080>. Switch scenarios (Normal / Red-light
runner / Accident / Rush queue) from the dashboard and watch the events feed:
evidence photos and clips land in `evidence/`.

> Free browser demo (simulated in your browser, no download):
> https://thisisforlearn.github.io/SignalEye/ (GitHub Pages, once enabled)

Inspect-first alternative: download `install.ps1`/`install.sh`, read it, then
run it. Installers only write inside `./SignalEye` in the current directory
(override with `SIGNALEYE_DIR`), verify SHA-256, and never touch system paths,
PATH, registry or require admin/sudo. Uninstall = delete the folder.
Note: the SHA-256 sums file ships in the same release (integrity against
corruption, not a signature against an author key).

## Build from source

Needs: CMake ≥3.20, Ninja, a GNU C++20 compiler (no Visual Studio required),
and network access once for pinned deps into `./third_party` + `./models`
(nothing is installed system-wide).

Windows (MSYS2 UCRT64 shell):

```powershell
.\tools\fetch_deps.ps1
cmake -S . -B build -G Ninja
cmake --build build
.\build\signaleye_tests.exe
.\build\signaleye.exe --source sim
```

Linux:

```bash
./tools/fetch_deps.sh     # needs: curl, tar
cmake -S . -B build -G Ninja && cmake --build build
./build/signaleye_tests && ./build/signaleye --source sim
```

## Run modes

| Mode | Command | What it uses |
|---|---|---|
| Simulation | `--source sim` | Built-in top-down toy intersection renderer + simulated detector (labelled `simulated` in the dashboard). Full signal/event logic runs for real. |
| Real camera | `--source esp32 --esp32 http://<ESP32-CAM-IP>` | ESP32-CAM stills (`GET /capture`) + YOLO11n ONNX on the mini-PC; lights driven back to the same ESP32 over HTTP (firmware in `firmware/esp32cam/`). |
| Photo test | `--source image --image tools/sample-bus.jpg` | Loops one photo through the real detector (smoke test). |

Dashboard controls: Auto (AI demand-adaptive) · Manual NS · Manual EW ·
All-Red · Emergency (all-red + buzzer, 60s) · Pedestrian call · Sim scenarios.

Config: copy `config.example.json` → `config.json` and edit (camera, detector,
signal timings, stop-line zones for *your* camera view, evidence, alerts,
lights backend, dashboard). **Never commit `config.json`** — it may hold
webhook/email/GSM secrets; it is git-ignored.

> **Security defaults:** the dashboard binds `127.0.0.1` with Host-header
> checks. If you set `dashboard.host` to anything non-loopback you **must**
> also set `dashboard.token` (the server refuses unauthenticated non-loopback
> API/stream/evidence requests). Webhook/email-API `https://` URLs are
> **refused** in this build (no TLS downgrade): use `http://` on a trusted
> LAN or a local TLS-terminating proxy. ESP32 `/light`+`/buzzer` are
> POST-only; set `lights.esp32_token` + firmware `SIGNALEYE_API_TOKEN` to
> require a shared secret there too.

## Hardware (toy model build)

AI engine: any old CPU-only mini-PC with 4 GB RAM (YOLO11n FP32 ONNX @640,
inference every 3rd frame; measured ~90–290 ms/inference on a Core i5-1335U —
set `detector.ort_threads` and `infer_every_frames` for weaker CPUs).
On-device: ESP32-CAM (OV2640) camera + 8-channel relay module
(relay-logic wiring: NS/EW enable+select channels encode R/Y/G via NC/NO
contacts, buzzer channel, spares — see firmware/README §3.1; bulbs in parallel pairs),
12V bulbs ×12, A7670C 4G modem (India bands) wired to the mini-PC,
LM2596 buck set to ~3.9V for the modem, 12V/3A + 5V/3A supplies,
zero-PCB (perfboard) for permanent wiring, jumpers, toy cars & road model.
Full step-by-step: [`docs/ASSEMBLY.md`](docs/ASSEMBLY.md) ·
Firmware + pin map: [`firmware/README.md`](firmware/README.md)

## Alerts (all optional, config-driven)

- **Webhook**: JSON POST with `image_jpeg_base64` + `clip_avi_base64`.
- **Email-API**: JSON POST to your mail relay (`email_api_url`, `X-API-Key`).
- **GSM (A7670C)**: SMS to `sms_numbers` + HTTP POST of the JPEG to
  `gsm.http_post_url` (a relay that then emails — modems should not do SMTP).
- **Dashboard + buzzer** always. No real police/emergency numbers are
  hard-coded anywhere; put your own demo contacts in `config.json` only.

Plate reading: optional recognition-only ONNX (`models/plate_rec.onnx` +
`models/plate_charset.txt`, see docs/ASSEMBLY.md). Without it, plate crops are
saved as evidence and the plate field stays empty — never guessed.

## Layout

```
src/        C++20 engine (detector, tracker, signal, events/evidence,
            alerts, lights, sources, dashboard server, sim renderer)
www/        dashboard (plain HTML/CSS/JS, no CDN, served by the binary)
firmware/   ESP32-CAM sketch (camera + relays + fail-safe AUTO cycle)
docs/       GitHub Pages demo (index.html) + assembly guide
tools/      fetch_deps.ps1 / fetch_deps.sh (deps into ./third_party only)
tests/      unit tests (tracker, signal, NMS, plate grammar, zones)
install.ps1 / install.sh    one-line installers (project dir only)
```

## Safety

Toy/low-voltage build. 12V DC only for bulbs; fuse the 12V rail; set the
LM2596 output with a multimeter **before** connecting the modem (3.9V target —
an overshoot kills it); never power the ESP32-CAM from a weak USB port
(brown-outs). This software is a demo/control aid, not a certified traffic
signal controller.

---
and also like have a md for your ai too for this project:
see at url : https://github.com/thisisforlearn/ai-pro
(and yes i just have split it now it is simpler for your agents to not mess with the md (and things like that )

---

Copyright © 2026 Vaibhav, SignalEye. GPL-3.0-or-later.
