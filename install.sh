#!/bin/sh
# docpatch installer — downloads verified prebuilt binary from GitHub Releases
# (or falls back to building from source with cc + make).
# Usage:
#   curl -fsSL https://raw.githubusercontent.com/raman20/docpatch/main/install.sh | sh
# Env vars:
#   DOCPATCH_INSTALL_DIR  Target directory (default: $HOME/.local/bin, or /usr/local/bin if root)
#   DOCPATCH_VERSION      Release tag e.g. v0.2.0 (default: latest)

set -eu

REPO="raman20/docpatch"
VERSION="${DOCPATCH_VERSION:-latest}"

if [ -n "${DOCPATCH_INSTALL_DIR:-}" ]; then
  INSTALL_DIR="$DOCPATCH_INSTALL_DIR"
elif [ -n "${INSTALL_DIR:-}" ]; then
  INSTALL_DIR="$INSTALL_DIR"
elif [ "$(id -u)" -eq 0 ]; then
  INSTALL_DIR="/usr/local/bin"
else
  INSTALL_DIR="$HOME/.local/bin"
fi

fetch() {
  url="$1"
  out="$2"
  if command -v curl >/dev/null 2>&1; then
    curl -fsSL "$url" -o "$out"
  elif command -v wget >/dev/null 2>&1; then
    wget -qO "$out" "$url"
  else
    echo "error: curl or wget is required" >&2
    exit 1
  fi
}

sha256_of() {
  if command -v sha256sum >/dev/null 2>&1; then
    sha256sum "$1" | awk '{print $1}'
  elif command -v shasum >/dev/null 2>&1; then
    shasum -a 256 "$1" | awk '{print $1}'
  else
    echo ""
  fi
}

OS="$(uname -s)"
ARCH="$(uname -m)"
ASSET=""

case "$OS:$ARCH" in
  Linux:x86_64|Linux:amd64)     ASSET="docpatch-linux-x86_64" ;;
  Linux:aarch64|Linux:arm64)    ASSET="docpatch-linux-aarch64" ;;
  Darwin:arm64|Darwin:aarch64)  ASSET="docpatch-darwin-arm64" ;;
  Darwin:x86_64)                ASSET="docpatch-darwin-x86_64" ;;
esac

TMP="$(mktemp -d)"
trap 'rm -rf "$TMP"' EXIT

mkdir -p "$INSTALL_DIR"

if [ -n "$ASSET" ]; then
  if [ "$VERSION" = "latest" ]; then
    BASE="https://github.com/$REPO/releases/latest/download"
  else
    BASE="https://github.com/$REPO/releases/download/$VERSION"
  fi

  echo "Downloading $ASSET ($VERSION) from GitHub Releases..."
  if fetch "$BASE/$ASSET" "$TMP/docpatch" && fetch "$BASE/SHA256SUMS.txt" "$TMP/SHA256SUMS.txt"; then
    EXPECTED="$(awk -v f="$ASSET" '$2 == f {print $1}' "$TMP/SHA256SUMS.txt")"
    ACTUAL="$(sha256_of "$TMP/docpatch")"
    if [ -n "$EXPECTED" ] && [ -n "$ACTUAL" ]; then
      if [ "$EXPECTED" != "$ACTUAL" ]; then
        echo "error: SHA-256 mismatch for $ASSET (expected $EXPECTED, got $ACTUAL)" >&2
        exit 1
      fi
      echo "Verified SHA-256: $ACTUAL"
    fi
    chmod +x "$TMP/docpatch"
    mv "$TMP/docpatch" "$INSTALL_DIR/docpatch"
    echo "Installed: $INSTALL_DIR/docpatch"
    "$INSTALL_DIR/docpatch" --version
    exit 0
  fi
  echo "Prebuilt binary unavailable; falling back to build from source..." >&2
fi

echo "Building docpatch from source (git + cc + make)..."
git clone --depth 1 "https://github.com/$REPO.git" "$TMP/src"
(cd "$TMP/src" && make && strip docpatch 2>/dev/null || true)
chmod +x "$TMP/src/docpatch"
mv "$TMP/src/docpatch" "$INSTALL_DIR/docpatch"
echo "Installed: $INSTALL_DIR/docpatch"
"$INSTALL_DIR/docpatch" --version
