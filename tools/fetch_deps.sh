#!/usr/bin/env bash
# SignalEye dependency fetcher (Linux). Downloads PINNED deps into this
# project dir only (third_party/, models/). Every artifact is SHA-256
# verified; a mismatch aborts loudly. No sudo, no system paths.
# ONNX Runtime: 1.22.1 no longer publishes a linux .tgz on GitHub, so the
# official NuGet package (same version) is used: headers + linux-x64 .so.
set -euo pipefail
cd "$(dirname "$0")/.."
step() { printf '[%3d%%] %s\n' "$1" "$2"; }

HASH_HTTP_LIB='a0a0c13dc086663863dbe6730a19716f7d3744904b6205496e8301750814dbd5'
HASH_JSON='9bea4c8066ef4a1c206b2be5a36302f8926f7fdc6087af5d20b417d0cf103ea6'
HASH_STB_IMAGE='dfc2aadd6295f67f677587773f25e5bf8c8ad427ed0db7c518525c91e72e020'
HASH_STB_WRITE='5d89edc8bffd848f3e138b2a1dbec67aaddbed591894bde16ade7c83dc233af9b'
HASH_ORT_NUPKG='7b091e012dcfef2f9cc965f2252041101b1840c748ffbc1c18ba047bd6508b1c'
HASH_ORT_SO='3907398e408dae083deb3439e8f643d9e26180ed614b29cc7d5ec342ce5ce06f'
HASH_ORT_PROV_SO='e4706ea02be3999167f000bb1ff7391c86e95d2d96f78eb33225c14b172a8451'
HASH_MODEL='634279b40c07c6391472c51ad45b81ebc48706a9a1fe72dd3396322acd0c053b'

verify() {  # verify <file> <expected> <name>
  local actual
  actual="$(sha256sum "$1" | awk '{print $1}')"
  if [ "$actual" != "$2" ]; then
    echo "SHA256 MISMATCH for $3" >&2
    echo "  expected: $2" >&2; echo "  actual:   $actual" >&2
    exit 1
  fi
  echo "  verified $3"
}
fetch() {  # fetch <url> <out> <hash> <name>
  if [ ! -f "$2" ]; then curl -fL --retry 3 -o "$2" "$1"; fi
  verify "$2" "$3" "$4"
}

mkdir -p third_party models third_party/onnxruntime/include third_party/onnxruntime/lib

step 10 "httplib.h (pinned v0.18.3)"
fetch 'https://raw.githubusercontent.com/yhirose/cpp-httplib/v0.18.3/httplib.h' \
  third_party/httplib.h "$HASH_HTTP_LIB" 'httplib.h'

step 25 "stb headers (content-pinned)"
fetch 'https://raw.githubusercontent.com/nothings/stb/master/stb_image.h' \
  third_party/stb_image.h "$HASH_STB_IMAGE" 'stb_image.h'
fetch 'https://raw.githubusercontent.com/nothings/stb/master/stb_image_write.h' \
  third_party/stb_image_write.h "$HASH_STB_WRITE" 'stb_image_write.h'

step 40 "nlohmann json v3.11.3"
fetch 'https://raw.githubusercontent.com/nlohmann/json/v3.11.3/single_include/nlohmann/json.hpp' \
  third_party/json.hpp "$HASH_JSON" 'json.hpp'

step 60 "ONNX Runtime 1.22.1 linux-x64 (NuGet, hash-verified)"
if [ -f third_party/onnxruntime/lib/libonnxruntime.so ]; then
  # Re-verify the extracted libraries on every run (audit M6/MEDIUM-1).
  verify third_party/onnxruntime/lib/libonnxruntime.so "$HASH_ORT_SO" 'libonnxruntime.so (already extracted)'
  if [ -f third_party/onnxruntime/lib/libonnxruntime_providers_shared.so ]; then
    verify third_party/onnxruntime/lib/libonnxruntime_providers_shared.so "$HASH_ORT_PROV_SO" 'libonnxruntime_providers_shared.so (already extracted)'
  fi
else
  TMPD="$(mktemp -d)"
  trap 'rm -rf "$TMPD"' EXIT
  fetch 'https://www.nuget.org/api/v2/package/Microsoft.ML.OnnxRuntime/1.22.1' \
    "$TMPD/ort.nupkg" "$HASH_ORT_NUPKG" 'Microsoft.ML.OnnxRuntime-1.22.1.nupkg'
  mkdir -p "$TMPD/x"
  (cd "$TMPD/x" && unzip -q "$TMPD/ort.nupkg")
  cp -r "$TMPD/x/build/native/include/." third_party/onnxruntime/include/
  cp "$TMPD/x/runtimes/linux-x64/native/libonnxruntime.so" third_party/onnxruntime/lib/
  cp "$TMPD/x/runtimes/linux-x64/native/libonnxruntime_providers_shared.so" third_party/onnxruntime/lib/ 2>/dev/null || true
  rm -rf "$TMPD"; trap - EXIT
fi

step 85 "YOLO11n ONNX model (hash-verified)"
fetch 'https://github.com/ultralytics/assets/releases/download/v8.3.0/yolo11n.onnx' \
  models/yolo11n.onnx "$HASH_MODEL" 'yolo11n.onnx'

step 100 "done - deps ready in $PWD"
echo 'Build:  cmake -S . -B build -G Ninja && cmake --build build'
echo 'Run:    ./build/signaleye --source sim'
