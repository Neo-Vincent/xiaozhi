#!/usr/bin/env bash
# Deploy xiaozhi-cli to the Phicomm R1 via adb and (optionally) run it.
# Usage: scripts/deploy_r1.sh [run]
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
ADB="${ADB:-adb}"
R1_IP="${R1_IP:-192.168.9.237:5555}"
DEST=/data/local/tmp/xz
NDK="${ANDROID_NDK:-${ANDROID_NDK_HOME:-}}"

"$ADB" connect "$R1_IP" >/dev/null 2>&1 || true
"$ADB" -s "$R1_IP" shell "mkdir -p $DEST"

echo "== pushing binary =="
"$ADB" -s "$R1_IP" push "$ROOT/build-android/xiaozhi_cli" "$DEST/"

echo "== pushing libc++_shared =="
# Prefer the NDK copy; release packages also bundle libc++_shared.so next to
# the binary so deployment works without an NDK installed.
LIBCXX=""
if [ -n "$NDK" ]; then
    LIBCXX="$NDK/toolchains/llvm/prebuilt/linux-x86_64/sysroot/usr/lib/arm-linux-androideabi/libc++_shared.so"
elif [ -f "$ROOT/build-android/libc++_shared.so" ]; then
    LIBCXX="$ROOT/build-android/libc++_shared.so"
fi
if [ -n "$LIBCXX" ] && [ -f "$LIBCXX" ]; then
    "$ADB" -s "$R1_IP" push "$LIBCXX" "$DEST/"
else
    echo "WARN: libc++_shared.so not found (set ANDROID_NDK or place it in build-android/)" >&2
fi

echo "== pushing wake word model (MNN) =="
"$ADB" -s "$R1_IP" shell "mkdir -p $DEST/models"
"$ADB" -s "$R1_IP" push "$ROOT/models/kws-zipformer-wenetspeech-3.3M-MNN" "$DEST/models/"
"$ADB" -s "$R1_IP" push "$ROOT/models/silero_vad.mnn" "$DEST/models/"

echo "== pushing local prompts (wake.wav / network.wav / alarm.wav) =="
"$ADB" -s "$R1_IP" shell "mkdir -p $DEST/prompts"
"$ADB" -s "$R1_IP" push "$ROOT"/prompts/*.wav "$DEST/prompts/"

echo "== setting perms =="
"$ADB" -s "$R1_IP" shell "chmod 755 $DEST/xiaozhi_cli"

if [ "${1:-}" = "run" ]; then
    echo "== running =="
    # OpenSL ES uses the normal app audio path (no /dev/snd, no SELinux
    # changes, no root). The CLI runs from the shell uid.
    # VAD_TRIGGER=1 bypasses the wake word: VAD speech opens a listening
    # session and sends the mic audio straight to the server (ASR test).
    RUN_ARGS=""
    if [ "${VAD_TRIGGER:-0}" = "1" ]; then
        echo "== VAD-trigger mode (no wake word) =="
        RUN_ARGS="--vad-trigger"
    else
        RUN_ARGS="-m $DEST/models/kws-zipformer-wenetspeech-3.3M-MNN"
    fi
    "$ADB" -s "$R1_IP" shell "cd $DEST && LD_LIBRARY_PATH=$DEST ./xiaozhi_cli $RUN_ARGS --vad-model $DEST/models/silero_vad.mnn --playback-rate 44100 --prompt-dir $DEST/prompts -u ${XIAOZHI_SERVER:-ws://192.168.9.100:8001/xiaozhi/v1}"
fi

echo "deploy done: $DEST"
