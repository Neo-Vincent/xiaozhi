#!/usr/bin/env bash
# Build webrtc-audio-processing v1.3 (AEC3) via meson into third_party/webrtc-apm-prefix
# Usage: scripts/build_webrtc_apm.sh [--android-armv7]
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
SRC="$ROOT/third_party/webrtc-audio-processing"
PREFIX="$ROOT/third_party/webrtc-apm-prefix"
BUILD_DIR="$ROOT/third_party/webrtc-apm-build"

MODE="${1:-host}"

if [ ! -d "$SRC" ]; then
    echo "Downloading webrtc-audio-processing v1.3..."
    mkdir -p "$ROOT/third_party"
    curl -L -o /tmp/wap.tgz "https://gitlab.freedesktop.org/pulseaudio/webrtc-audio-processing/-/archive/v1.3/webrtc-audio-processing-v1.3.tar.gz"
    tar xzf /tmp/wap.tgz -C "$ROOT/third_party"
    mv "$ROOT/third_party/webrtc-audio-processing-v1.3" "$SRC"
fi

rm -rf "$BUILD_DIR" "$PREFIX"
mkdir -p "$BUILD_DIR" "$PREFIX"

if [ "$MODE" = "host" ]; then
    meson setup "$BUILD_DIR" "$SRC" \
        --prefix="$PREFIX" \
        --buildtype=release \
        -Ddefault_library=static
    meson compile -C "$BUILD_DIR"
    meson install -C "$BUILD_DIR"
else
    echo "Cross build must be driven via the NDK; use scripts/build_android.sh instead."
    exit 1
fi
echo "webrtc-audio-processing installed to $PREFIX"
