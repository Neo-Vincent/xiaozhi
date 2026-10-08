#!/usr/bin/env bash
# Cross-build the fully-static armv7 `kws_helper` (sherpa-onnx keyword spotter)
# for the ReSpeaker Core v2. The result has no dynamic dependencies and runs on
# the board's Debian 9 / glibc 2.24 despite sherpa's newer glibc requirements.
#
# Prerequisites (host, x86_64):
#   - An arm-linux-gnueabihf cross toolchain with a static sysroot. Either the
#     Ubuntu packages (gcc-arm-linux-gnueabihf / g++-arm-linux-gnueabihf) or an
#     extracted prefix. Point XC at a prefix containing usr/bin and
#     usr/arm-linux-gnueabihf (the sysroot).
#   - A static build of sherpa-onnx v1.13.8 (BUILD_SHARED_LIBS=OFF) including
#     the static onnxruntime. See respeaker/README.md for the exact cmake line.
#
# Usage: XC=... SHERPA_SRC=... SHERPA_BUILD=... ./build_kws_helper.sh
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
XC="${XC:-/tmp/opencode/xc}"
SHERPA_SRC="${SHERPA_SRC:-/tmp/opencode/sherpa-src}"
SHERPA_BUILD="${SHERPA_BUILD:-/tmp/opencode/sherpa-build}"
OUT="${OUT:-$ROOT/build-respeaker}"
CXX="${CXX:-$XC/usr/bin/arm-linux-gnueabihf-g++-13}"
SYSROOT="${SYSROOT:-$XC/usr/arm-linux-gnueabihf}"

export LD_LIBRARY_PATH="$XC/usr/lib/x86_64-linux-gnu:$XC/usr/lib:${LD_LIBRARY_PATH:-}"

for f in "$ROOT/src/wake_word_sherpa.cc" "$SHERPA_SRC/sherpa-onnx/c-api/c-api.h" \
         "$SHERPA_BUILD/lib/libsherpa-onnx-c-api.a" \
         "$SHERPA_BUILD/_deps/onnxruntime-src/lib/libonnxruntime.a"; do
    [ -e "$f" ] || { echo "ERROR: missing $f" >&2; exit 1; }
done
[ -x "$CXX" ] || { echo "ERROR: cross compiler not found: $CXX" >&2; exit 1; }

mkdir -p "$OUT"
echo "[kws] cross-compiling static kws_helper"
"$CXX" --sysroot="$SYSROOT" -static -O2 -std=gnu++14 -fno-omit-frame-pointer \
    -I"$ROOT/src" -I"$SHERPA_SRC" \
    "$ROOT/tools/kws_helper.cc" "$ROOT/src/wake_word_sherpa.cc" \
    -o "$OUT/kws_helper" \
    -Wl,--start-group \
    "$SHERPA_BUILD/lib/libsherpa-onnx-c-api.a" \
    "$SHERPA_BUILD/lib/libsherpa-onnx-core.a" \
    "$SHERPA_BUILD/lib/libkaldi-native-fbank-core.a" \
    "$SHERPA_BUILD/lib/libkissfft-float.a" \
    "$SHERPA_BUILD/lib/libkaldi-decoder-core.a" \
    "$SHERPA_BUILD/lib/libsherpa-onnx-kaldifst-core.a" \
    "$SHERPA_BUILD/lib/libssentencepiece_core.a" \
    "$SHERPA_BUILD/_deps/onnxruntime-src/lib/libonnxruntime.a" \
    "$SHERPA_BUILD/lib/libsherpa-onnx-fstfar.a" \
    "$SHERPA_BUILD/lib/libsherpa-onnx-fst.a" \
    -Wl,--end-group \
    -lpthread -lm -ldl

echo "[kws] done: $OUT/kws_helper"
file "$OUT/kws_helper" || true
ls -la "$OUT/kws_helper"