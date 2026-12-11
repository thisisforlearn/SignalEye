<# SignalEye smoke test: unit tests + 4 simulation scenarios with
   expected-event assertions. Exit code 0 = ship-ready for simulation. #>
$ErrorActionPreference = 'Continue'
$root = Split-Path -Parent $PSScriptRoot
Set-Location $root
$fail = 0
function Check($name, $cond) {
  if ($cond) { Write-Host "PASS: $name" } else { Write-Host "FAIL: $name"; $script:fail++ }
}

if (-not (Test-Path build\signaleye_tests.exe)) { Write-Host "build first: cmake --build build"; exit 2 }
Write-Host "== unit tests =="
& .\build\signaleye_tests.exe | Select-Object -Last 1
Check "unit tests pass" ($LASTEXITCODE -eq 0)

function Run-Scenario($name, $scenario, $secs, $port) {
  $args = @('--source','sim','--duration',"$secs",'--port',"$port")
  if ($scenario) { $args += @('--scenario', $scenario) }
  $out = & .\build\signaleye.exe @args 2>&1 | Out-String
  return $out
}

Write-Host "== normal (expect 0 vehicle alerts) =="
$o = Run-Scenario normal $null 20 18201
Check "normal: no RED_LIGHT" ($o -notmatch 'RED_LIGHT')
Check "normal: no ACCIDENT" ($o -notmatch 'ACCIDENT')

Write-Host "== queue (expect 0 vehicle alerts) =="
$o = Run-Scenario queue 'queue' 20 18202
Check "queue: no RED_LIGHT" ($o -notmatch 'RED_LIGHT')
Check "queue: no ACCIDENT" ($o -notmatch 'ACCIDENT')

Write-Host "== redlight (expect >=1 RED_LIGHT) =="
$o = Run-Scenario redlight 'redlight' 12 18203
Check "redlight: detected" ($o -match 'RED_LIGHT')

Write-Host "== accident (expect >=1 ACCIDENT) =="
$o = Run-Scenario accident 'accident' 15 18204
Check "accident: detected" ($o -match 'ACCIDENT')

Write-Host "== evidence files =="
$jpgs = @(Get-ChildItem evidence\*.jpg -ErrorAction SilentlyContinue)
$avis = @(Get-ChildItem evidence\*.avi -ErrorAction SilentlyContinue)
Check "evidence jpg exists" ($jpgs.Count -ge 1)
Check "evidence avi exists" ($avis.Count -ge 1)

Write-Host "== dashboard API =="
$p = Start-Process .\build\signaleye.exe -ArgumentList '--source','sim','--port','18205' -PassThru -WindowStyle Hidden
try {
  Start-Sleep -Seconds 3
  $state = curl.exe -s http://127.0.0.1:18205/api/state
  Check "/api/state ok" ($state -match '"phase"')
  $health = curl.exe -s http://127.0.0.1:18205/api/health
  Check "/api/health ok" ($health -match '"ok":true')
  $dash = curl.exe -s http://127.0.0.1:18205/
  Check "dashboard / served" ($dash -match 'SIGNALEYE|SignalEye')
  # Negative tests (loop-2 audit): rebinding + CSRF shapes must be refused.
  $bad = curl.exe -s -o NUL -w "%{http_code}" -H "Host: evil.example.com" http://127.0.0.1:18205/api/state
  Check "bad Host -> 403" ($bad -eq '403')
  $bad2 = curl.exe -s -o NUL -w "%{http_code}" -X POST -H "Content-Type: application/json" -H "Origin: http://evil.example.com" -d '{"action":"all_red"}' http://127.0.0.1:18205/api/control
  Check "bad Origin -> 403" ($bad2 -eq '403')
  $bad3 = curl.exe -s -o NUL -w "%{http_code}" -X POST -H "Content-Type: text/plain" -d 'action=all_red' http://127.0.0.1:18205/api/control
  Check "wrong Content-Type -> 415" ($bad3 -eq '415')
} finally { Stop-Process -Id $p.Id -Force -ErrorAction SilentlyContinue }

if ($fail -eq 0) { Write-Host "`nSMOKE TEST: ALL PASS"; exit 0 }
Write-Host "`nSMOKE TEST: $fail FAILURES"; exit 1
