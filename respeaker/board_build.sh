#!/usr/bin/env bash
# Native build of xiaozhi-cli for the Seeed ReSpeaker Core v2 (RK3229, armv7,
# Debian 9 / gcc 6.3). Uses the board's librespeaker SDK for the 6-mic front-end
# (AEC/beamforming/NR) and ALSA/PulseAudio for playback.
#
# This avoids CMake because the image ships cmake 3.7 (no C++17 standard
# support) and instead compiles the Linux sources directly with g++.
#
# Prerequisites on the board (see respeaker/README.md):
#   - librespeaker headers+lib  (librespeaker-dev, or extracted into $XZ_SDK)
#   - libopus headers+lib       (libopus-dev, or extracted into $XZ_SDK)
#   - libasound2-dev, libssl-dev, g++
#
# Usage:  ./board_build.sh [source_dir]
# Env:    XZ_SDK   prefix holding usr/include/opus, usr/include/respeaker
#                  and usr/lib/arm-linux-gnueabihf/libopus.a
#                  (default: $HOME/xz-sdk/root)
set -euo pipefail

SRC="$(cd "${1:-$(dirname "$0")/..}" && pwd)"
OUT="${OUT:-$SRC/build-respeaker}"
SDK="${XZ_SDK:-$HOME/xz-sdk/root}"

CXX="${CXX:-g++}"
CC="${CC:-gcc}"
JOBS="${JOBS:-$(nproc)}"
KWS="${KWS:-0}"

OPUS_INC="$SDK/usr/include"
RESPEAKER_INC="$SDK/usr/include/respeaker"
RESPEAKER_LIB="/usr/lib/arm-linux-gnueabihf/librespeaker.so.2"
SNOWBOY_LIB="/usr/lib/arm-linux-gnueabihf/libsnowboy.so"

if [[ ! -f "$RESPEAKER_INC/respeaker.h" ]]; then
    echo "ERROR: librespeaker headers not found at $RESPEAKER_INC" >&2
    echo "       install librespeaker-dev or set XZ_SDK" >&2
    exit 1
fi
if [[ ! -f "$RESPEAKER_LIB" ]]; then
    echo "ERROR: $RESPEAKER_LIB not found" >&2
    exit 1
fi

# libopus: prefer the extracted static archive (self-contained), else system.
OPUS_LINK=""
if [[ -f "$SDK/usr/lib/arm-linux-gnueabihf/libopus.a" ]]; then
    OPUS_LINK="$SDK/usr/lib/arm-linux-gnueabihf/libopus.a"
else
    OPUS_LINK="-l:libopus.so.0"
fi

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
    src/log_store.cc
    src/opus_codec.cc
    src/aec_calib.cc
    src/resampler.cc
    src/vad.cc
    src/prompt.cc
    src/key_monitor.cc
    src/audio_io.cc
    src/audio_io_respeaker.cc
    src/respeaker_rt_shim.cc
    src/aec_stub.cc
    src/wake_word_helper.cc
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

DEFS=(-DXZ_BUILD_WAKE_WORD=0 -DXZ_USE_RESPEAKER_BACKEND)
INCS=(-I"$SRC/src" -I"$SRC/third_party" -I"$SRC/third_party/cJSON"
      -I"$SRC/third_party/minimp3"
      -I"$OPUS_INC" -I"$OPUS_INC/opus" -I"$RESPEAKER_INC")
FLAGS=(-std=gnu++14 -O2 -fno-omit-frame-pointer -Wall -Wno-unused-parameter
       -include cstddef)

if [[ "$KWS" == "1" ]]; then
    echo "KWS=1 requested but this build has no sherpa-onnx; ignoring." >&2
fi

mkdir -p "$OUT"
echo "[build] source : $SRC"
echo "[build] output : $OUT"
echo "[build] sdk    : $SDK"

pids=()
compile_one() {
    local srcfile="$1"
    local obj="$OUT/$(echo "$srcfile" | tr '/' '_').o"
    if [[ "$srcfile" == *.c ]]; then
        $CC -std=gnu11 -O2 -Wall -Wno-unused-parameter \
            "${INCS[@]}" -c "$SRC/$srcfile" -o "$obj"
    else
        $CXX "${FLAGS[@]}" "${DEFS[@]}" "${INCS[@]}" -c "$SRC/$srcfile" -o "$obj"
    fi
}

# Bounded-parallel compile (background jobs are subshells of this shell and
# inherit the arrays above). Abort on the first failure.
for s in "${SOURCES[@]}"; do
    compile_one "$s" &
    while (( $(jobs -rp | wc -l) >= JOBS )); do
        wait -n || { echo "[build] compile FAILED" >&2; exit 1; }
    done
done
wait || { echo "[build] compile FAILED" >&2; exit 1; }

OBJS=()
for s in "${SOURCES[@]}"; do
    OBJS+=("$OUT/$(echo "$s" | tr '/' '_').o")
done

echo "[build] linking"
# OpenSSL: the image is inconsistent (Debian libssl1.1 1.1.0l in /usr/lib, a
# newer 1.1.1c pair in /usr/local with libssl.so.1.1 symlinked to it, so the
# dynamic link mixes 1.1.1c with 1.1.0l). Link the matching 1.1.1c static
# archives to sidestep the version skew (the app only needs ws:// anyway).
OPENSSL_LIBS=()
if [[ -f /usr/local/lib/libssl.a && -f /usr/local/lib/libcrypto.a ]]; then
    OPENSSL_LIBS=(/usr/local/lib/libssl.a /usr/local/lib/libcrypto.a -lz)
else
    OPENSSL_LIBS=(-lssl -lcrypto)
fi

$CXX "${OBJS[@]}" -o "$OUT/xiaozhi_cli" \
    "$OPUS_LINK" \
    "$RESPEAKER_LIB" \
    "$SNOWBOY_LIB" \
    -lasound "${OPENSSL_LIBS[@]}" -lpthread -ldl -lm

echo "[build] done: $OUT/xiaozhi_cli"
ls -la "$OUT/xiaozhi_cli"