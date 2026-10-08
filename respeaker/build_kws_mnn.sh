#!/usr/bin/env bash
# Cross-build MNN + kaldi-native-fbank static libs for the ReSpeaker Core v2
# with the GCC 6.3 toolchain that matches the board (glibc 2.24 /
# libstdc++ GLIBCXX_3.4.22). The board's natively-built xiaozhi_cli then links
# them and runs the MNN keyword spotter in-process.
#
# Prerequisites (host, x86_64):
#   - The GCC 6.3 cross toolchain: respeaker/setup_gcc6_toolchain.sh
#     (defaults to <repo>/toolchain/gcc6)
#   - Network on first run (FetchContent pulls MNN + kaldi-native-fbank), or set
#     MNN_SRC / KNF_SRC to existing checkouts.
#
# Usage: XC6=... ./respeaker/build_kws_mnn.sh
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
XC6="${XC6:-$ROOT/toolchain/gcc6}"
BUILD="${BUILD:-$ROOT/build-respeaker-kws}"
STAGE="${STAGE:-$BUILD/stage}"

export LD_LIBRARY_PATH="$XC6/usr/lib/x86_64-linux-gnu:$XC6/usr/lib:${LD_LIBRARY_PATH:-}"
[ -x "$XC6/usr/bin/arm-linux-gnueabihf-g++-6" ] || {
    echo "ERROR: GCC 6.3 cross not found under XC6=$XC6" >&2
    echo "       run: XC6=$XC6 respeaker/setup_gcc6_toolchain.sh" >&2
    exit 1
}

SRC_ARGS=()
[ -n "${MNN_SRC:-}" ] && SRC_ARGS+=(-DFETCHCONTENT_SOURCE_DIR_MNN="$MNN_SRC")
[ -n "${KNF_SRC:-}" ] && SRC_ARGS+=(-DFETCHCONTENT_SOURCE_DIR_KALDI_NATIVE_FBANK="$KNF_SRC")

echo "[kws] configuring MNN + kaldi-native-fbank (GCC 6.3 cross)"
cmake -S "$ROOT/respeaker/kws_mnn" -B "$BUILD" \
    -DCMAKE_TOOLCHAIN_FILE="$ROOT/cmake/respeaker-gcc6.toolchain.cmake" \
    -DCMAKE_BUILD_TYPE=Release \
    -DXC6="$XC6" "${SRC_ARGS[@]}"
echo "[kws] building"
cmake --build "$BUILD" -j"$(nproc)"

echo "[kws] staged libs:"
ls -la "$STAGE/lib"
file "$STAGE/lib/libMNN.a" | sed 's/^/  /'