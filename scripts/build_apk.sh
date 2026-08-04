#!/usr/bin/env bash
# Build a signed APK wrapping the xiaozhi CLI engine.
#
# Prerequisites:
#   - Android NDK (ANDROID_NDK)
#   - Android build-tools (aapt2, d8, apksigner, zipalign) - ANDROID_BUILD_TOOLS
#   - Android platform android.jar (API 22) - ANDROID_PLATFORM_JAR
#   - JDK (javac, keytool)
#
# Builds:
#   - libxiaozhi.so (armeabi-v7a, OpenSL ES audio backend)
#   - classes.dex
#   - xiaozhi.apk (signed with a self-signed debug key)
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
NDK="${ANDROID_NDK:-${ANDROID_NDK_HOME:-}}"
BT="${ANDROID_BUILD_TOOLS:-/home/neo/android-14}"
ANDROID_JAR="${ANDROID_PLATFORM_JAR:-/home/neo/android-5.1.1/android.jar}"
ABI=armeabi-v7a
API=22

APP="$ROOT/android/app"
OUT="$ROOT/android/out"
LIB_OUT="$OUT/lib/$ABI"

usage() {
    echo "Usage: $0 [options]"
    echo "  -a <ndk>   Android NDK path"
    echo "  -b <dir>   build-tools dir (default \$ANDROID_BUILD_TOOLS)"
    echo "  -j <jar>   android.jar (default \$ANDROID_PLATFORM_JAR)"
    echo "  -h         help"
    exit 0
}

while getopts "a:b:j:h" opt; do
    case "$opt" in
        a) NDK="$OPTARG" ;;
        b) BT="$OPTARG" ;;
        j) ANDROID_JAR="$OPTARG" ;;
        h) usage ;;
        *) usage ;;
    esac
done

if [ -z "$NDK" ] || [ ! -d "$NDK" ]; then
    echo "ERROR: Android NDK not found (ANDROID_NDK or -a)"
    exit 1
fi
for t in aapt2 d8 apksigner zipalign; do
    if ! command -v $t >/dev/null 2>&1 && [ ! -f "$BT/$t" ]; then
        echo "ERROR: $t not found in $BT"
        exit 1
    fi
done

TOOLCHAIN="$NDK/toolchains/llvm/prebuilt/linux-x86_64"
export PATH="$TOOLCHAIN/bin:$PATH"
export PATH="$BT:$PATH"

# Reuse the ARM deps built by scripts/build_android.sh.
OPUS_INC="$ROOT/third_party/opus-android/$ABI/include/opus"
OPUS_LIB="$ROOT/third_party/opus-android/$ABI/lib/libopus.a"
WAP_INC="$ROOT/third_party/webrtc-apm-android/$ABI/include/webrtc-audio-processing-1"
WAP_ABSL="$ROOT/third_party/webrtc-apm-android/$ABI/include"
WAP_LIB="$ROOT/third_party/webrtc-apm-android/$ABI/lib/libwebrtc-audio-processing-1.a"
SHERPA_INC="$ROOT/third_party/sherpa-onnx"
SHERPA_LIB="$ROOT/third_party/sherpa-android/$ABI/libsherpa-onnx-c-api.so"
OPENSSL_INC="$ROOT/third_party/openssl-android/$ABI/include"
OPENSSL_SSL="$ROOT/third_party/openssl-android/$ABI/lib/libssl.a"
OPENSSL_CRYPTO="$ROOT/third_party/openssl-android/$ABI/lib/libcrypto.a"
MAD_INC="$ROOT/third_party/mad-android/$ABI/include"
MAD_LIB="$ROOT/third_party/mad-android/$ABI/lib/libmad.a"
ALSA_INC="$ROOT/third_party/alsa-prefix/include"
ALSA_LIB="$ROOT/third_party/alsa-prefix/lib/libasound.so"

# Build libmad for ARM if missing.
if [ ! -f "$MAD_LIB" ]; then
    echo "[apk] building libmad (ARM)..."
    ANDROID_NDK="$NDK" "$ROOT/scripts/build_libmad.sh" android >/dev/null 2>&1
fi

rm -rf "$OUT"
mkdir -p "$LIB_OUT" "$OUT/dex" "$OUT/classes" "$OUT/res"
CMAKE_OUT="$ROOT/android/build-cmake"

# ---------------------------------------------------------------------------
# 1. Build libxiaozhi.so
# ---------------------------------------------------------------------------
echo "[apk] building libxiaozhi.so ($ABI)..."
rm -rf "$CMAKE_OUT"
cmake -S "$ROOT/android" -B "$CMAKE_OUT" \
    -DCMAKE_TOOLCHAIN_FILE="$ROOT/cmake/android-armv7.toolchain.cmake" \
    -DANDROID_NDK="$NDK" \
    -DANDROID_ABI="$ABI" \
    -DANDROID_PLATFORM="android-$API" \
    -DANDROID_STL=c++_shared \
    -DXZ_SRC_DIR="$ROOT/src" \
    -DXZ_THIRD_PARTY_DIR="$ROOT/third_party" \
    -DXZ_OPUS_INCLUDE="$OPUS_INC" \
    -DXZ_OPUS_LIB="$OPUS_LIB" \
    -DXZ_WEBRTC_APM_INCLUDE="$WAP_INC" \
    -DXZ_WEBRTC_APM_ABSL_INCLUDE="$WAP_ABSL" \
    -DXZ_WEBRTC_APM_LIB="$WAP_LIB" \
    -DXZ_SHERPA_INCLUDE="$SHERPA_INC" \
    -DXZ_SHERPA_LIB="$SHERPA_LIB" \
    -DXZ_OPENSSL_INCLUDE="$OPENSSL_INC" \
    -DXZ_OPENSSL_SSL_LIB="$OPENSSL_SSL" \
    -DXZ_OPENSSL_CRYPTO_LIB="$OPENSSL_CRYPTO" \
    -DXZ_MAD_INCLUDE="$MAD_INC" \
    -DXZ_MAD_LIB="$MAD_LIB" \
    -DXZ_ALSA_INCLUDE="$ALSA_INC" \
    -DXZ_ALSA_LIB="$ALSA_LIB"
cmake --build "$CMAKE_OUT" -j"$(nproc)"
cp "$CMAKE_OUT/libxiaozhi.so" "$LIB_OUT/"

# Copy dependent .so (sherpa c-api + onnxruntime + libc++_shared).
cp "$ROOT/third_party/sherpa-android/$ABI/libsherpa-onnx-c-api.so" "$LIB_OUT/"
cp "$ROOT/third_party/sherpa-android/$ABI/libsherpa-onnx-cxx-api.so" "$LIB_OUT/"
cp "$ROOT/third_party/sherpa-android/$ABI/libonnxruntime.so" "$LIB_OUT/"
cp "$TOOLCHAIN/sysroot/usr/lib/arm-linux-androideabi/libc++_shared.so" "$LIB_OUT/"

# ---------------------------------------------------------------------------
# 1b. Package bundled assets: wake-word model + VAD model + default config.
#     The app extracts these into its data dir on first run, so no manual copy
#     is needed after install.
# ---------------------------------------------------------------------------
echo "[apk] packaging assets (models + config)..."
ASSETS="$APP/src/main/assets"
rm -rf "$ASSETS"
mkdir -p "$ASSETS/models"
if [ ! -d "$ROOT/models/sherpa-onnx-kws-zipformer-wenetspeech-3.3M-2024-01-01" ] \
    || [ ! -f "$ROOT/models/silero_vad.onnx" ]; then
    echo "ERROR: models missing; run scripts/fetch_models.sh first"
    exit 1
fi
cp -r "$ROOT/models/sherpa-onnx-kws-zipformer-wenetspeech-3.3M-2024-01-01" "$ASSETS/models/"
# test_wavs are not needed at runtime; drop them to keep the APK small.
rm -rf "$ASSETS/models/sherpa-onnx-kws-zipformer-wenetspeech-3.3M-2024-01-01/test_wavs"
cp "$ROOT/models/silero_vad.onnx" "$ASSETS/models/"
cat > "$ASSETS/config.json" << 'EOF'
{
  "server_url": "ws://192.168.9.100:8001/xiaozhi/v1/",
  "token": "",
  "device_id": "",
  "client_id": "",
  "wake_word": "你好小智",
  "protocol_version": 1,
  "sample_rate": 16000,
  "playback_rate": 48000,
  "frame_duration_ms": 60,
  "use_aec": true,
  "use_audio": true,
  "input_device": "plughw:1,0",
  "output_device": "plughw:2,0"
}
EOF

# ---------------------------------------------------------------------------
# 2. Compile resources
# ---------------------------------------------------------------------------
echo "[apk] compiling resources..."
aapt2 compile --dir "$APP/src/main/res" -o "$OUT/res/"
aapt2 link -o "$OUT/base.apk" \
    -I "$ANDROID_JAR" \
    --manifest "$APP/src/main/AndroidManifest.xml" \
    -A "$ASSETS" \
    "$OUT/res/"*.flat \
    --java "$OUT/classes" \
    --auto-add-overlay

# ---------------------------------------------------------------------------
# 3. Compile Java + dex
# ---------------------------------------------------------------------------
echo "[apk] compiling java..."
mkdir -p "$OUT/classes/com"
javac -source 7 -target 7 -bootclasspath "$ANDROID_JAR" \
    -d "$OUT/classes" \
    "$OUT/classes/com/xiaozhi/cli/R.java" \
    $(find "$APP/src/main/java" -name "*.java")

echo "[apk] dexing..."
d8 --release --min-api 22 --lib "$ANDROID_JAR" \
    --output "$OUT/dex" \
    $(find "$OUT/classes" -name "*.class")

# ---------------------------------------------------------------------------
# 4. Package + align + sign
# ---------------------------------------------------------------------------
echo "[apk] packaging..."
cp "$OUT/dex/classes.dex" "$OUT/classes.dex"
# Add classes.dex and native libs into the apk.
(cd "$OUT" && zip -q -r base.apk classes.dex lib)
zipalign -f 4 "$OUT/base.apk" "$OUT/aligned.apk"

echo "[apk] signing..."
# Keep the keystore outside $OUT (which is rm -rf'd each build) so the signing
# key is stable across builds and `pm install -r` (upgrade) keeps working
# without an uninstall/reinstall cycle.
KS="$ROOT/android/debug.keystore"
[ -f "$KS" ] || keytool -genkeypair -keystore "$KS" -storepass android \
    -alias androiddebugkey -keypass android -keyalg RSA -keysize 2048 \
    -validity 10000 -dname "CN=Android Debug,O=Android,C=US" 2>/dev/null
apksigner sign --ks "$KS" --ks-pass pass:android \
    --key-pass pass:android --out "$OUT/xiaozhi.apk" "$OUT/aligned.apk"

echo
echo "=== APK ready: $OUT/xiaozhi.apk ==="
