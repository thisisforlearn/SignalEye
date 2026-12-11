<# SignalEye dependency fetcher (Windows).
   Downloads PINNED deps into this project dir only (third_party/, models/).
   Every artifact is SHA-256-verified; a mismatch aborts loudly.
   Nothing is installed system-wide, nothing touches C:. Idempotent. #>
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot

# --- pinned hashes (update deliberately with a version bump + re-verify) ---
$HashHttplib   = 'A0A0C13DC086663863DBE6730A19716F7D3744904B6205496E8301750814DBD5'
$HashJson      = '9BEA4C8066EF4A1C206B2BE5A36302F8926F7FDC6087AF5D20B417D0CF103EA6'
$HashStbImage  = 'DFC2AADDA6295F67F677587773F25E5BF8C8AD427ED0DB7C518525C91E72E020'
$HashStbWrite  = '5D89EDC8BFFD848F3E138B2A1DBEC67AADBED591894BDE16ADE7C83DC233AF9B'
$HashOrtWinZip = '855276CD4BE3CDA14FE636C69EB038D75BF5BCD552BDA1193A5D79C51F436DFE'
$HashOrtDll    = '7788F3F38E9A339003F7D7E1BF47F928287CF409BB5273273149E1282FBF503F'
$HashOrtProv   = '7A71DBEE513692AEB0BD2346A50AE0EDD28C8B34DEFC17254605A29E81C60569'
$HashModel     = '634279B40C07C6391472C51AD45B81EBC48706A9A1FE72DD3396322ACD0C053B'

function Step($msg, $pct) { Write-Host ("[{0,3}%] {1}" -f $pct, $msg) }
function Verify-Hash($path, $expected, $name) {
  $h = (Get-FileHash $path -Algorithm SHA256).Hash
  if ($h -ne $expected) {
    throw "SHA256 MISMATCH for $name`n  expected: $expected`n  actual:   $h`nRefusing to continue."
  }
  Write-Host "  verified $name"
}
function Fetch($url, $out, $expected, $name) {
  if (Test-Path $out) { Verify-Hash $out $expected $name; return }
  curl.exe -fL -o $out $url
  if ($LASTEXITCODE -ne 0) { throw "download failed: $name ($url)" }
  Verify-Hash $out $expected $name
}

Set-Location $root
New-Item -ItemType Directory -Force -Path third_party, models | Out-Null

Step "httplib.h (pinned v0.18.3)" 10
Fetch 'https://raw.githubusercontent.com/yhirose/cpp-httplib/v0.18.3/httplib.h' third_party\httplib.h $HashHttplib 'httplib.h'

Step "stb headers (content-pinned)" 25
Fetch 'https://raw.githubusercontent.com/nothings/stb/master/stb_image.h' third_party\stb_image.h $HashStbImage 'stb_image.h'
Fetch 'https://raw.githubusercontent.com/nothings/stb/master/stb_image_write.h' third_party\stb_image_write.h $HashStbWrite 'stb_image_write.h'

Step "nlohmann json v3.11.3" 40
Fetch 'https://raw.githubusercontent.com/nlohmann/json/v3.11.3/single_include/nlohmann/json.hpp' third_party\json.hpp $HashJson 'json.hpp'

Step "ONNX Runtime 1.22.1 win-x64 (zip, hash-verified)" 60
if (Test-Path third_party\onnxruntime\lib\onnxruntime.dll) {
  # Re-verify the extracted binaries on every run (audit M6/MEDIUM-1: a
  # tampered/planted DLL must not persist behind a green "done").
  Verify-Hash third_party\onnxruntime\lib\onnxruntime.dll $HashOrtDll 'onnxruntime.dll (already extracted)'
  if (Test-Path third_party\onnxruntime\lib\onnxruntime_providers_shared.dll) {
    Verify-Hash third_party\onnxruntime\lib\onnxruntime_providers_shared.dll $HashOrtProv 'onnxruntime_providers_shared.dll (already extracted)'
  }
} else {
  Fetch 'https://github.com/microsoft/onnxruntime/releases/download/v1.22.1/onnxruntime-win-x64-1.22.1.zip' third_party\ort-win.zip $HashOrtWinZip 'onnxruntime-win-x64-1.22.1.zip'
  $tmp = Join-Path $root 'third_party\ort-extract'
  Expand-Archive -Force third_party\ort-win.zip -DestinationPath $tmp
  $inner = Get-ChildItem $tmp -Directory | Select-Object -First 1
  New-Item -ItemType Directory -Force -Path third_party\onnxruntime\include, third_party\onnxruntime\lib | Out-Null
  Copy-Item "$($inner.FullName)\include\*" third_party\onnxruntime\include\ -Recurse -Force
  Copy-Item "$($inner.FullName)\lib\*.lib", "$($inner.FullName)\lib\*.dll" third_party\onnxruntime\lib\ -Force
  Remove-Item third_party\ort-win.zip -Force
  Remove-Item $tmp -Recurse -Force
}

Step "YOLO11n ONNX model (hash-verified)" 85
Fetch 'https://github.com/ultralytics/assets/releases/download/v8.3.0/yolo11n.onnx' models\yolo11n.onnx $HashModel 'yolo11n.onnx'

Step "done - deps ready in $root" 100
Write-Host "Build:  cmake -S . -B build -G Ninja ; cmake --build build"
Write-Host "Run:    .\build\signaleye.exe --source sim"
