# SignalEye — maintainer release checklist

Primary repo: https://github.com/thisisforlearn/SignalEye
Mirror: https://gitlab.com/neko-meow/SignalEye

One-line installers (files in the repo root, served via `raw.githubusercontent.com`):

```powershell
# Windows PowerShell
irm https://raw.githubusercontent.com/thisisforlearn/SignalEye/main/install.ps1 | iex
```

```bash
# Linux / macOS bash
curl -fsSL https://raw.githubusercontent.com/thisisforlearn/SignalEye/main/install.sh | bash
```

Optional overrides: set `SIGNALEYE_DIR`, `SIGNALEYE_VERSION` (default `latest`,
a bare `1.2.3` is treated as `v1.2.3`) or `SIGNALEYE_MIRROR=gitlab` before running.

## 1. Build

Windows (MSYS2 MinGW64 shell, `g++` + CMake + Ninja):

```powershell
cmake -S . -B build-win -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build-win
ctest --test-dir build-win --output-on-failure
```

Linux (`g++` + CMake + Ninja):

```bash
cmake -S . -B build-linux -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build-linux
ctest --test-dir build-linux --output-on-failure
```

Both builds must link against the bundled ONNX Runtime (the matching
`onnxruntime.dll` / `libonnxruntime.so` ships inside the release archives).

## 2. Assemble the release trees

Create two staging trees with exactly this layout (nothing system-wide, no
absolute paths inside the archives):

```
SignalEye/
  signaleye.exe            # Windows only (signaleye on Linux)
  onnxruntime.dll          # Windows: onnxruntime_providers_shared.dll if required by the build
  libonnxruntime.so        # Linux only (name must match the binary's RPATH / loader expectation)
  models/
    yolo11n.onnx
  www/                     # dashboard static assets from www/
  config.example.json
  docs/
```

Notes:

- `www/` is copied verbatim from the repo's `www/`.
- `docs/` is copied verbatim from the repo's `docs/`.
- Do **not** ship a real `config.json`, `evidence/`, build dirs, or test outputs.
- On Linux, run `chmod +x SignalEye/signaleye` before packing (and verify it survives the tarball).
- Zip the Windows folder so the archive root contains `SignalEye/`:
  `signaleye-windows-x64.zip` → `SignalEye/signaleye.exe`, …
- Tar the Linux folder the same way (top-level `SignalEye/`):
  `signaleye-linux-x64.tar.gz` → `SignalEye/signaleye`, …

Example packing (from a clean release work dir):

```powershell
Compress-Archive -Path .\win\SignalEye -DestinationPath .\signaleye-windows-x64.zip
```

```bash
tar -czf signaleye-linux-x64.tar.gz SignalEye
```

## 3. Checksums

Generate one `SHA256SUMS.txt` per release containing **both** assets, one line
each, format `<hash>  <filename>` (two spaces):

```
<64-hex-sha256-of-signaleye-windows-x64.zip>  signaleye-windows-x64.zip
<64-hex-sha256-of-signaleye-linux-x64.tar.gz>  signaleye-linux-x64.tar.gz
```

The installers download this file from the same release, pick the line for
their asset, and abort on mismatch. Regenerate it after any re-pack — never
edit it by hand.

```bash
sha256sum signaleye-windows-x64.zip signaleye-linux-x64.tar.gz > SHA256SUMS.txt
# Windows equivalent: (Get-FileHash <file> -Algorithm SHA256).Hash.ToLower() + "  " + <file>
```

## 4. Publish on GitHub (primary)

1. Tag and create release `vX.Y.Z` (e.g. `v0.1.0`) at
   https://github.com/thisisforlearn/SignalEye/releases/new
2. Upload exactly 3 assets: `signaleye-windows-x64.zip`,
   `signaleye-linux-x64.tar.gz`, `SHA256SUMS.txt`.
3. Release notes: headline changes + full commit range since the previous tag.
4. Publishing un-drafts the `releases/latest/download/…` URLs the installers use
   by default — confirm the release is marked Latest, not pre-release (unless intended).

## 5. Mirror to GitLab

1. Create the same tag/release (`vX.Y.Z`) at
   https://gitlab.com/neko-meow/SignalEye/-/releases
2. Upload the same 3 assets (`signaleye-windows-x64.zip`,
   `signaleye-linux-x64.tar.gz`, `SHA256SUMS.txt`) and verify the download
   URLs resolve, e.g.
   `https://gitlab.com/neko-meow/SignalEye/-/releases/vX.Y.Z/downloads/signaleye-windows-x64.zip`
   and the `permalink/latest` variant used by `SIGNALEYE_MIRROR=gitlab`.
3. Push the tag: `git push gitlab vX.Y.Z`.

## 6. Docs

- If the install command, default URLs, or asset names changed, update the
  README/docs install snippets and the demo/documentation link.
- Otherwise no doc change is required; `docs/` inside the archives is a
  snapshot of the repo `docs/` at release time.

## 7. Verify the one-line installers from a clean directory

Use an empty throwaway directory so `$PWD/SignalEye` is freshly created.
Never test against a real user install.

Windows PowerShell (from a clean dir):

```powershell
irm https://raw.githubusercontent.com/thisisforlearn/SignalEye/main/install.ps1 | iex
cd SignalEye
.\signaleye.exe --source sim
```

Also test a pinned version and the mirror:
`$env:SIGNALEYE_VERSION='vX.Y.Z'` / `$env:SIGNALEYE_MIRROR='gitlab'`, and a
custom dir via `$env:SIGNALEYE_DIR`.

Linux (from a clean dir):

```bash
curl -fsSL https://raw.githubusercontent.com/thisisforlearn/SignalEye/main/install.sh | bash
cd SignalEye
./signaleye --source sim
```

Smoke test (both platforms):

- Dashboard responds at http://127.0.0.1:8080
- No missing-DLL / missing-library error at startup (`ldd ./signaleye` on Linux)
- `models/yolo11n.onnx` loads; sim source produces frames/evidence
- Re-run the installer over the same dir: it succeeds, your `config.json` and
  `evidence/` survive untouched, and extra files you dropped into `models/`
  are still there (see §9)

## 8. Config preservation behaviour

Installers are idempotent upgrade-in-place tools, not reinstallers:

- They extract to a hidden staging folder next to the install dir
  (`.signaleye-install-staging-<guid>` / `.signaleye-install-staging.XXXXXXXX`),
  verify SHA256, then copy over the existing `SignalEye/` folder. The install
  dir is never deleted wholesale, so extra files under `models/` survive.
- Before copying, `config.json` and `evidence/` (if present) are backed up
  into the staging area and restored afterwards — an existing `config.json`
  is **never overwritten** by an upgrade. Fresh installs ship only
  `config.example.json`; users copy it to `config.json` themselves.
- Staging (including the downloaded zip/tarball and backups) is removed in a
  `finally`/`trap EXIT` cleanup, success or failure.
- Nothing is written outside the install dir and its staging sibling: no
  Program Files / system paths, no `sudo`, no PATH, registry, or
  ExecutionPolicy changes.

## 9. Troubleshooting pointers for the checklist

- SHA256 mismatch → re-uploaded an asset without regenerating `SHA256SUMS.txt`; re-pack and re-upload all 3 assets together.
- Installer 404 on `latest` → release is draft/pre-release or not marked Latest on GitHub, or the GitLab `permalink/latest` asset link is missing.
- Linux `not found` from `ldd` → the ONNX Runtime `.so` is missing/misnamed in the tarball, or the host lacks distro runtime libs (installer prints an apt hint; it never runs `sudo` itself).
