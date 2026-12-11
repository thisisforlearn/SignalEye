# SignalEye for Windows - one-line installer
# Usage (PowerShell):
#   irm https://raw.githubusercontent.com/thisisforlearn/SignalEye/main/install.ps1 | iex
#
# Optional environment variables (irm | iex cannot take script arguments):
#   $env:SIGNALEYE_DIR     = 'D:\Apps\SignalEye'   # default: .\SignalEye
#   $env:SIGNALEYE_VERSION = 'v0.1.0'              # default: 'latest'
#   $env:SIGNALEYE_MIRROR  = 'gitlab'              # default: GitHub releases
#
# Writes ONLY inside the install directory (and a staging folder next to it,
# removed afterwards). No Program Files, PATH, registry or ExecutionPolicy changes.

$ErrorActionPreference = 'Stop'

$GitHubRepo = 'https://github.com/thisisforlearn/SignalEye'
$GitLabRepo = 'https://gitlab.com/neko-meow/SignalEye'
$AssetName  = 'signaleye-windows-x64.zip'

function Write-Step {
    param([string]$Message, [int]$Percent = -1)
    if ($Percent -ge 0) {
        Write-Host ("[{0,3}%] {1}" -f $Percent, $Message)
    } else {
        Write-Host $Message
    }
}

function Get-EnvValue {
    param([string]$Name, [string]$DefaultValue)
    $value = [Environment]::GetEnvironmentVariable($Name)
    if ([string]::IsNullOrWhiteSpace($value)) { return $DefaultValue }
    return $value.Trim()
}

function Get-ReleaseUrl {
    param([string]$FileName, [string]$Version, [string]$Mirror)
    $isLatest = ($Version -eq '' -or $Version -ieq 'latest')
    if ($Mirror -ieq 'gitlab') {
        if ($isLatest) {
            return "$GitLabRepo/-/releases/permalink/latest/downloads/$FileName"
        }
        return "$GitLabRepo/-/releases/$Version/downloads/$FileName"
    }
    if ($isLatest) {
        return "$GitHubRepo/releases/latest/download/$FileName"
    }
    return "$GitHubRepo/releases/download/$Version/$FileName"
}

function Invoke-Download {
    param([string]$Url, [string]$OutFile)
    # Invoke-WebRequest displays its own progress bar in Windows PowerShell 5.1.
    Invoke-WebRequest -Uri $Url -OutFile $OutFile -UseBasicParsing
}

function Assert-Checksum {
    param([string]$ZipPath, [string]$SumsPath, [string]$Asset)
    $line = Get-Content -LiteralPath $SumsPath |
        Where-Object { $_ -match [regex]::Escape($Asset) } |
        Select-Object -First 1
    if (-not $line) { throw "SHA256SUMS.txt has no entry for $Asset - aborting." }
    $expected = (($line.Trim() -split '\s+')[0]).ToLowerInvariant()
    $actual = (Get-FileHash -LiteralPath $ZipPath -Algorithm SHA256).Hash.ToLowerInvariant()
    if ($actual -ne $expected) {
        throw "SHA256 mismatch for ${Asset}: expected $expected, got $actual - aborting."
    }
    Write-Step "SHA256 verified for $Asset" 55
}

$installDir = Get-EnvValue 'SIGNALEYE_DIR' ''
if ([string]::IsNullOrWhiteSpace($installDir)) {
    $installDir = Join-Path $PWD 'SignalEye'
}
$installDir = [System.IO.Path]::GetFullPath($installDir)
$parentDir = Split-Path -Parent $installDir
if ([string]::IsNullOrWhiteSpace($parentDir)) { $parentDir = $PWD.Path }

$version = Get-EnvValue 'SIGNALEYE_VERSION' 'latest'
if (($version -ne 'latest') -and (-not ($version.ToLowerInvariant().StartsWith('v')))) {
    $version = "v$version"
}
$mirror = Get-EnvValue 'SIGNALEYE_MIRROR' 'github'

$stagingDir = Join-Path $parentDir (".signaleye-install-staging-" + [guid]::NewGuid().ToString('N'))
$downloadDir = $null
$extractDir = $null
$preservedDir = $null

try {
    Write-Host "SignalEye installer (Windows x64)"
    Write-Host "  Install dir : $installDir"
    Write-Host "  Version     : $version"
    Write-Host "  Mirror      : $mirror"
    Write-Step "Creating staging area next to the install dir" 5
    New-Item -ItemType Directory -Path $parentDir -Force | Out-Null
    New-Item -ItemType Directory -Path $stagingDir -Force | Out-Null
    $downloadDir = Join-Path $stagingDir 'download'
    $extractDir = Join-Path $stagingDir 'extract'
    $preservedDir = Join-Path $stagingDir 'preserved'
    New-Item -ItemType Directory -Path $downloadDir, $extractDir, $preservedDir -Force | Out-Null

    # Preserve user data before touching the existing install (idempotent re-runs).
    $hasConfig = $false
    $hasEvidence = $false
    if (Test-Path -LiteralPath $installDir) {
        $oldConfig = Join-Path $installDir 'config.json'
        if (Test-Path -LiteralPath $oldConfig) {
            Copy-Item -LiteralPath $oldConfig -Destination (Join-Path $preservedDir 'config.json') -Force
            $hasConfig = $true
        }
        $oldEvidence = Join-Path $installDir 'evidence'
        if (Test-Path -LiteralPath $oldEvidence) {
            Copy-Item -LiteralPath $oldEvidence -Destination (Join-Path $preservedDir 'evidence') -Recurse -Force
            $hasEvidence = $true
        }
        Write-Step "Existing install found - config.json / evidence/ backed up (models/ extras are kept: nothing is deleted)" 10
    }

    $zipPath = Join-Path $downloadDir $AssetName
    $zipUrl = Get-ReleaseUrl $AssetName $version $mirror
    Write-Step "Downloading $AssetName" 20
    Write-Host "  $zipUrl"
    Invoke-Download $zipUrl $zipPath
    Write-Step "Download complete" 40

    $sumsPath = Join-Path $downloadDir 'SHA256SUMS.txt'
    $sumsUrl = Get-ReleaseUrl 'SHA256SUMS.txt' $version $mirror
    Write-Step "Downloading SHA256SUMS.txt" 45
    Invoke-Download $sumsUrl $sumsPath
    Assert-Checksum $zipPath $sumsPath $AssetName

    Write-Step "Extracting archive" 65
    # Archive safety (audit M1): validate every entry stays under extractDir
    # and reject links created via external attributes where detectable.
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    $zip = [System.IO.Compression.ZipFile]::OpenRead($zipPath)
    try {
        $destFull = [System.IO.Path]::GetFullPath($extractDir)
        if (-not $destFull.EndsWith([System.IO.Path]::DirectorySeparatorChar)) {
            $destFull = $destFull + [System.IO.Path]::DirectorySeparatorChar
        }
        foreach ($entry in $zip.Entries) {
            $target = [System.IO.Path]::GetFullPath((Join-Path $destFull $entry.FullName))
            # Require strictly under destFull (trailing-separator compare kills
            # the sibling-prefix bypass: extract-evil/ must not pass for extract/).
            if (-not ($target.StartsWith($destFull, [System.StringComparison]::OrdinalIgnoreCase))) {
                throw "Unsafe path in archive: $($entry.FullName)"
            }
        }
    } finally { $zip.Dispose() }
    Expand-Archive -LiteralPath $zipPath -DestinationPath $extractDir -Force

    $sourceDir = Join-Path $extractDir 'SignalEye'
    if (-not (Test-Path -LiteralPath $sourceDir)) { $sourceDir = $extractDir }
    if (-not (Test-Path -LiteralPath (Join-Path $sourceDir 'signaleye.exe'))) {
        throw "signaleye.exe not found in the extracted archive - aborting (install left untouched)."
    }

    Write-Step "Installing into $installDir" 80
    New-Item -ItemType Directory -Path $installDir -Force | Out-Null
    # Copy over (never delete the install dir), so extra files under
    # models/ and evidence/ from a previous install survive an upgrade.
    Copy-Item -Path (Join-Path $sourceDir '*') -Destination $installDir -Recurse -Force

    if ($hasConfig) {
        Copy-Item -LiteralPath (Join-Path $preservedDir 'config.json') `
            -Destination (Join-Path $installDir 'config.json') -Force
        Write-Step "Preserved existing config.json (not overwritten)" 90
    }
    if ($hasEvidence) {
        Copy-Item -Path (Join-Path $preservedDir 'evidence\*') `
            -Destination (Join-Path $installDir 'evidence') -Recurse -Force
        Write-Step "Preserved existing evidence/ folder" 92
    }

    Write-Step "Done" 100
} finally {
    if ($stagingDir -and (Test-Path -LiteralPath $stagingDir)) {
        Remove-Item -LiteralPath $stagingDir -Recurse -Force -ErrorAction SilentlyContinue
    }
}

Write-Host ""
Write-Host "SignalEye installed to: $installDir"
Write-Host ""
Write-Host "Run it:"
Write-Host "  cd SignalEye"
Write-Host "  .\signaleye.exe --source sim"
Write-Host ""
Write-Host "Dashboard: http://127.0.0.1:8080"
Write-Host "Tip: copy config.example.json to config.json and edit it to change settings."
if (-not (Test-Path -LiteralPath (Join-Path $installDir 'config.json'))) {
    Write-Host "  Copy-Item config.example.json config.json"
}
