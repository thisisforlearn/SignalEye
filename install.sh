#!/usr/bin/env bash
# SignalEye for Linux - one-line installer
# Usage:
#   curl -fsSL https://raw.githubusercontent.com/thisisforlearn/SignalEye/main/install.sh | bash
#
# Optional environment variables:
#   SIGNALEYE_DIR=/path/to/SignalEye       default: $PWD/SignalEye
#   SIGNALEYE_VERSION=v0.1.0                default: latest
#   SIGNALEYE_MIRROR=gitlab                 default: GitHub releases
#
# Writes ONLY inside the install directory (and a staging folder next to it,
# removed afterwards). No sudo, no system paths.
set -euo pipefail

GITHUB_REPO="https://github.com/thisisforlearn/SignalEye"
GITLAB_REPO="https://gitlab.com/neko-meow/SignalEye"

INSTALL_DIR="${SIGNALEYE_DIR:-$PWD/SignalEye}"
VERSION="${SIGNALEYE_VERSION:-latest}"
MIRROR="${SIGNALEYE_MIRROR:-github}"
if [ "$VERSION" != "latest" ]; then
  case "$VERSION" in
    v*) ;;
    *) VERSION="v$VERSION" ;;
  esac
fi

release_url() {
  # release_url <filename>
  if [ "$MIRROR" = "gitlab" ]; then
    if [ "$VERSION" = "latest" ]; then
      printf '%s/-/releases/permalink/latest/downloads/%s\n' "$GITLAB_REPO" "$1"
    else
      printf '%s/-/releases/%s/downloads/%s\n' "$GITLAB_REPO" "$VERSION" "$1"
    fi
  else
    if [ "$VERSION" = "latest" ]; then
      printf '%s/releases/latest/download/%s\n' "$GITHUB_REPO" "$1"
    else
      printf '%s/releases/download/%s/%s\n' "$GITHUB_REPO" "$VERSION" "$1"
    fi
  fi
}

download() {
  # download <url> <outfile>
  curl -fL --retry 3 --progress-bar -o "$2" "$1"
}

os="$(uname -s)"
arch="$(uname -m)"
case "$os" in
  Linux)
    case "$arch" in
      x86_64|amd64) ASSET="signaleye-linux-x64.tar.gz" ;;
      *) echo "Unsupported architecture: $arch (only x86_64 releases are published)." >&2; exit 1 ;;
    esac
    ;;
  Darwin)
    cat <<'EOF'
macOS is not supported by a prebuilt release yet - build SignalEye from source:
  git clone https://github.com/thisisforlearn/SignalEye.git
  cd SignalEye
  cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
  cmake --build build
  ./build/signaleye --source sim
EOF
    exit 1
    ;;
  *)
    echo "Unsupported operating system: $os" >&2
    exit 1
    ;;
esac

WORK_DIR="$(mktemp -d)"
PARENT_DIR="$(dirname "$INSTALL_DIR")"
mkdir -p "$PARENT_DIR"
STAGING_DIR="$(mktemp -d "$PARENT_DIR/.signaleye-install-staging.XXXXXXXX")"

cleanup() {
  [ -n "${WORK_DIR:-}" ] && rm -rf "$WORK_DIR"
  [ -n "${STAGING_DIR:-}" ] && rm -rf "$STAGING_DIR"
}
trap cleanup EXIT

echo "SignalEye installer ($os $arch)"
echo "  Install dir : $INSTALL_DIR"
echo "  Version     : $VERSION"
echo "  Mirror      : $MIRROR"

# Preserve user data before touching an existing install (idempotent re-runs).
PRESERVED_DIR="$WORK_DIR/preserved"
mkdir -p "$PRESERVED_DIR"
HAS_CONFIG=0
HAS_EVIDENCE=0
if [ -d "$INSTALL_DIR" ]; then
  if [ -f "$INSTALL_DIR/config.json" ]; then
    cp "$INSTALL_DIR/config.json" "$PRESERVED_DIR/config.json"
    HAS_CONFIG=1
  fi
  if [ -d "$INSTALL_DIR/evidence" ]; then
    cp -a "$INSTALL_DIR/evidence" "$PRESERVED_DIR/evidence"
    HAS_EVIDENCE=1
  fi
  echo "Existing install found - config.json / evidence/ backed up (models/ extras are kept: nothing is deleted)."
fi

ASSET_URL="$(release_url "$ASSET")"
SUMS_URL="$(release_url "SHA256SUMS.txt")"
echo "[10%] Downloading $ASSET"
echo "  $ASSET_URL"
download "$ASSET_URL" "$WORK_DIR/$ASSET"
echo "[45%] Downloading SHA256SUMS.txt"
download "$SUMS_URL" "$WORK_DIR/SHA256SUMS.txt"

echo "[55%] Verifying SHA256"
grep -F "  $ASSET" "$WORK_DIR/SHA256SUMS.txt" > "$WORK_DIR/$ASSET.sha256" || true
if [ ! -s "$WORK_DIR/$ASSET.sha256" ]; then
  echo "SHA256SUMS.txt has no entry for $ASSET - aborting." >&2
  exit 1
fi
if command -v sha256sum >/dev/null 2>&1; then
  (cd "$WORK_DIR" && sha256sum -c "$ASSET.sha256")
elif command -v shasum >/dev/null 2>&1; then
  EXPECTED="$(awk -v f="$ASSET" '$2 == f { print $1 }' "$WORK_DIR/$ASSET.sha256")"
  ACTUAL="$(shasum -a 256 "$WORK_DIR/$ASSET" | awk '{ print $1 }')"
  if [ "$ACTUAL" != "$EXPECTED" ]; then
    echo "SHA256 mismatch for $ASSET: expected $EXPECTED, got $ACTUAL - aborting." >&2
    exit 1
  fi
  echo "$ASSET: OK"
else
  echo "No sha256sum or shasum found - cannot verify checksum, aborting." >&2
  exit 1
fi

echo "[65%] Extracting archive"
# Archive safety (audit M1/M9): reject absolute paths, any '..' path
# COMPONENT (incl. trailing bare ..), and non-regular entries (links/devices/fifos).
if tar -tzf "$WORK_DIR/$ASSET" | grep -Eq '(^/|^[A-Za-z]:|(^|/)\.\.(/|$))'; then
  echo "Archive contains unsafe paths - aborting." >&2
  exit 1
fi
if tar -tvzf "$WORK_DIR/$ASSET" | grep -Eq '^[lhbcpsS]'; then
  echo "Archive contains links/devices/fifos - aborting." >&2
  exit 1
fi
tar -xzf "$WORK_DIR/$ASSET" -C "$STAGING_DIR"

SOURCE_DIR="$STAGING_DIR/SignalEye"
if [ ! -d "$SOURCE_DIR" ]; then
  SOURCE_DIR="$STAGING_DIR"
fi
if [ ! -f "$SOURCE_DIR/signaleye" ]; then
  echo "signaleye binary not found in the extracted archive - aborting (install left untouched)." >&2
  exit 1
fi

echo "[80%] Installing into $INSTALL_DIR"
mkdir -p "$INSTALL_DIR"
# Copy over (never delete the install dir), so extra files under
# models/ and evidence/ from a previous install survive an upgrade.
cp -a "$SOURCE_DIR"/. "$INSTALL_DIR"/

if [ "$HAS_CONFIG" = "1" ]; then
  cp "$PRESERVED_DIR/config.json" "$INSTALL_DIR/config.json"
  echo "[90%] Preserved existing config.json (not overwritten)"
fi
if [ "$HAS_EVIDENCE" = "1" ]; then
  mkdir -p "$INSTALL_DIR/evidence"
  cp -a "$PRESERVED_DIR/evidence"/. "$INSTALL_DIR/evidence"/
  echo "[92%] Preserved existing evidence/ folder"
fi

chmod +x "$INSTALL_DIR/signaleye"

if command -v ldd >/dev/null 2>&1; then
  if ldd "$INSTALL_DIR/signaleye" 2>&1 | grep -q 'not found'; then
    echo ""
    echo "Warning: ldd reports missing shared libraries:"
    ldd "$INSTALL_DIR/signaleye" 2>&1 | grep 'not found' || true
    echo "Hint (run it yourself, the installer does not use sudo):"
    echo "  sudo apt update && sudo apt install -y libonnxruntime1.17.1 || true  # package name varies by distro"
    echo "  # or install the runtime libraries your distro provides for ONNX Runtime."
  fi
fi

echo "[100%] Done"
echo ""
echo "SignalEye installed to: $INSTALL_DIR"
echo ""
echo "Run it:"
echo "  cd \"$INSTALL_DIR\""
echo "  ./signaleye --source sim"
echo ""
echo "Dashboard: http://127.0.0.1:8080"
echo "Tip: copy config.example.json to config.json and edit it to change settings."
if [ ! -f "$INSTALL_DIR/config.json" ]; then
  echo "  cp config.example.json config.json"
fi
