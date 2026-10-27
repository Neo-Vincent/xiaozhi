#!/usr/bin/env bash
# Cross-build the whole xiaozhi_cli for the Seeed ReSpeaker Core v2 on the host
# (no board-side compilation). Uses the GCC 6.3 toolchain that matches the board
# (glibc 2.24 / libstdc++ 6.3) so the resulting dynamically-linked binary runs
# on the board, linking the board's librespeaker/ALSA/OpenSSL and the
# cross-built static MNN KWS libs.
#
# Prerequisites (run once):
#   XC6=/tmp/...        -> use toolchain/gcc6
#   respeaker/setup_gcc6_toolchain.sh     # GCC 6.3 cross toolchain
#   respeaker/setup_board_sysroot.sh      # board headers/libs on the host
#   respeaker/build_kws_mnn.sh            # MNN + kaldi-native-fbank static libs
#
# Env:
#   XC6             GCC 6.3 prefix        (default <repo>/toolchain/gcc6)
#   BOARD_SYSROOT   board sysroot         (default <repo>/toolchain/board-sysroot)
#   KWS_MNN_DIR     staged MNN libs/inc   (default <repo>/build-respeaker-kws/stage)
#   OUT             output dir            (default <repo>/build-respeaker)
#   JOBS            parallel compiles     (default nproc)
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
OUT="${OUT:-$ROOT/build-respeaker}"
XC6="${XC6:-$ROOT/toolchain/gcc6}"
SYS="${BOARD_SYSROOT:-$ROOT/toolchain/board-sysroot}"
KWS_MNN_DIR="${KWS_MNN_DIR:-$ROOT/build-respeaker-kws/stage}"
JOBS="${JOBS:-$(nproc)}"

export LD_LIBRARY_PATH="$XC6/usr/lib/x86_64-linux-gnu:$XC6/usr/lib:${LD_LIBRARY_PATH:-}"

CXX="$XC6/usr/bin/arm-linux-gnueabihf-g++-6"
CC="$XC6/usr/bin/arm-linux-gnueabihf-gcc-6"
[ -x "$CXX" ] || { echo "ERROR: GCC 6.3 cross not found: $CXX (run respeaker/setup_gcc6_toolchain.sh)" >&2; exit 1; }
for f in "$SYS/usr/include/respeaker/respeaker.h" "$SYS/usr/lib/arm-linux-gnueabihf/librespeaker.so.2" \
         "$KWS_MNN_DIR/lib/libMNN.a"; do
    [ -e "$f" ] || { echo "ERROR: missing $f (run the setup scripts in the header)" >&2; exit 1; }
done

SYSROOT_FLAG="--sysroot=$XC6"
ARCH_FLAGS=(-march=armv7-a -mfpu=neon -mfloat-abi=hard)

SOURCES=(
    src/main.cc
    src/app.cc
    src/state_machine.cc
    src/config.cc
    src/config_server.cc
    src/http_server.cc
    src/system_info.cc
    src/websocket.cc
    src/protocol.cc
    src/log.cc
    src/opus_codec.cc
    src/aec_calib.cc
    src/resampler.cc
    src/vad.cc
    src/vad_mnn/silero_vad_mnn.cc
    src/prompt.cc
    src/key_monitor.cc
    src/audio_io.cc
    src/audio_io_respeaker.cc
    src/respeaker_rt_shim.cc
    src/aec_stub.cc
    src/wake_word_mnn.cc
    src/kws_mnn/feature_extractor.cc
    src/kws_mnn/symbol_table.cc
    src/kws_mnn/context_graph.cc
    src/kws_mnn/mnn_models.cc
    src/kws_mnn/keyword_decoder.cc
    src/kws_mnn/kws.cc
    src/mcp/mcp_server.cc
    src/mcp/http_stream.cc
    src/mcp/media_player_impl.cc
    src/mcp/bluetooth.cc
    src/mcp/bluetooth_stub.cc
    src/mcp/led.cc
    src/mcp/tools/bluetooth_tool.cc
    src/mcp/tools/music_tool.cc
    src/mcp/tools/volume_tool.cc
    src/mcp/tools/aec_tool.cc
    src/mcp/tools/led_tool.cc
    src/wifi.cc
    src/wifi_stub.cc
    src/volume.cc
    src/volume_stub.cc
    third_party/cJSON/cJSON.c
)

DEFS=(-DXZ_USE_MNN_VAD=1 -DXZ_USE_RESPEAKER_BACKEND)
if [ "${XZ_ENABLE_LOG_PAGE:-0}" = "1" ]; then
    SOURCES+=(src/log_store.cc)
    DEFS+=(-DXZ_ENABLE_LOG_PAGE=1)
fi
INCS=(-I"$ROOT/src" -I"$ROOT/third_party" -I"$ROOT/third_party/cJSON"
      -I"$ROOT/third_party/minimp3"
      -I"$SYS/usr/include" -I"$SYS/usr/include/respeaker" -I"$SYS/usr/include/opus"
      -I"$SYS/usr/local/include"
      -I"$KWS_MNN_DIR/include")
FLAGS=(-std=gnu++14 -O2 -fno-omit-frame-pointer -Wall -Wno-unused-parameter
       -include cstddef)

mkdir -p "$OUT"
echo "[cross] source : $ROOT"
echo "[cross] output : $OUT"
echo "[cross] xc6    : $XC6"
echo "[cross] sysroot: $SYS"

compile_one() {
    local srcfile="$1"
    local obj="$OUT/$(echo "$srcfile" | tr '/' '_').o"
    if [[ "$srcfile" == *.c ]]; then
        $CC "$SYSROOT_FLAG" "${ARCH_FLAGS[@]}" -std=gnu11 -O2 -Wall \
            -Wno-unused-parameter "${INCS[@]}" -c "$ROOT/$srcfile" -o "$obj"
    else
        $CXX "$SYSROOT_FLAG" "${ARCH_FLAGS[@]}" "${FLAGS[@]}" "${DEFS[@]}" \
            "${INCS[@]}" -c "$ROOT/$srcfile" -o "$obj"
    fi
}

for s in "${SOURCES[@]}"; do
    compile_one "$s" &
    while (( $(jobs -rp | wc -l) >= JOBS )); do
        wait -n || { echo "[cross] compile FAILED" >&2; exit 1; }
    done
done
wait || { echo "[cross] compile FAILED" >&2; exit 1; }

OBJS=()
for s in "${SOURCES[@]}"; do
    OBJS+=("$OUT/$(echo "$s" | tr '/' '_').o")
done

echo "[cross] linking"
# Board-specific shared libs (librespeaker/ALSA/snowboy) + static libopus/OpenSSL.
$CXX "$SYSROOT_FLAG" "${ARCH_FLAGS[@]}" "${OBJS[@]}" -o "$OUT/xiaozhi_cli" \
    -L"$SYS/usr/lib/arm-linux-gnueabihf" \
    "$SYS/usr/lib/arm-linux-gnueabihf/libopus.a" \
    -lrespeaker -lsnowboy -lasound \
    "$SYS/usr/lib/arm-linux-gnueabihf/libz.a" \
    -L"$SYS/usr/local/lib" -lssl -lcrypto \
    -Wl,--start-group \
    "$KWS_MNN_DIR/lib/libMNN.a" \
    "$KWS_MNN_DIR/lib/libkaldi-native-fbank-core.a" \
    "$KWS_MNN_DIR/lib/libkissfft-float.a" \
    -Wl,--end-group \
    -latomic -lpthread -ldl -lm -lrt \
    -Wl,--allow-shlib-undefined

echo "[cross] done: $OUT/xiaozhi_cli"
file "$OUT/xiaozhi_cli"
ls -la "$OUT/xiaozhi_cli"