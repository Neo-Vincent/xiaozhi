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

echo "== pushing sherpa-onnx libs (v1.9.15 onnxruntime + v1.12.21 c-api) =="
# The R1 (Android 5.1 linker) needs an onnxruntime with legacy DT_HASH.
# Use sherpa-onnx v1.9.15 onnxruntime + v1.12.21 C API (known-good combo).
"$ADB" -s "$R1_IP" push "$ROOT/third_party/sherpa-112/onnxruntime/armeabi-v7a/libonnxruntime.so" "$DEST/"
"$ADB" -s "$R1_IP" push "$ROOT/third_party/sherpa-112/c-api/armeabi-v7a/libsherpa-onnx-c-api.so" "$DEST/"
"$ADB" -s "$R1_IP" push "$ROOT/third_party/sherpa-112/c-api/armeabi-v7a/libsherpa-onnx-cxx-api.so" "$DEST/"

echo "== pushing libc++_shared =="
if [ -n "$NDK" ]; then
    "$ADB" -s "$R1_IP" push "$NDK/toolchains/llvm/prebuilt/linux-x86_64/sysroot/usr/lib/arm-linux-androideabi/libc++_shared.so" "$DEST/"
fi

echo "== pushing wake word model =="
"$ADB" -s "$R1_IP" shell "mkdir -p $DEST/models"
"$ADB" -s "$R1_IP" push "$ROOT/models/sherpa-onnx-kws-zipformer-wenetspeech-3.3M-2024-01-01" "$DEST/models/"
"$ADB" -s "$R1_IP" push "$ROOT/models/silero_vad.onnx" "$DEST/models/"

echo "== pushing audio setup script =="
"$ADB" -s "$R1_IP" push "$ROOT/scripts/r1-setup-audio.sh" "$DEST/"
"$ADB" -s "$R1_IP" push "$ROOT/scripts/r1-selinux-permissive.sh" "$DEST/"

echo "== setting perms =="
"$ADB" -s "$R1_IP" shell "chmod 755 $DEST/xiaozhi_cli $DEST/r1-setup-audio.sh $DEST/r1-selinux-permissive.sh"

if [ "${1:-}" = "run" ]; then
    echo "== running =="
    # SELinux must be permissive: the APK/shell context is denied /dev/snd
    # under Enforcing. Also apply the stock AK7755 config before starting.
    "$ADB" -s "$R1_IP" shell "cd $DEST && LD_LIBRARY_PATH=$DEST sh r1-selinux-permissive.sh; sh r1-setup-audio.sh; LD_LIBRARY_PATH=$DEST ./xiaozhi_cli -m $DEST/models/sherpa-onnx-kws-zipformer-wenetspeech-3.3M-2024-01-01 --vad-model $DEST/models/silero_vad.onnx -u ${XIAOZHI_SERVER:-ws://192.168.9.100:8001/xiaozhi/v1}"
fi

echo "deploy done: $DEST"
