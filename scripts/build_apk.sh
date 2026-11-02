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
ABI="${XZ_ABI:-armeabi-v7a}"     # override with XZ_ABI=arm64-v8a
API="${XZ_API:-22}"              # override with XZ_API=22..36 (d8 --min-api)
CAPTURE_BACKEND="${CAPTURE_BACKEND:-opensl}"  # default capture backend in the
                                 # bundled config.json ("opensl" | "uni4mic")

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
OPENSSL_INC="$ROOT/third_party/openssl-android/$ABI/include"
OPENSSL_SSL="$ROOT/third_party/openssl-android/$ABI/lib/libssl.a"
OPENSSL_CRYPTO="$ROOT/third_party/openssl-android/$ABI/lib/libcrypto.a"
MINIMP3_INC="$ROOT/third_party/minimp3"

# minimp3 is a single header (third_party/minimp3/minimp3.h) - no build needed.

# Toolchain file matching the requested ABI.
case "$ABI" in
    armeabi-v7a) TOOLCHAIN_FILE="$ROOT/cmake/android-armv7.toolchain.cmake" ;;
    arm64-v8a)   TOOLCHAIN_FILE="$ROOT/cmake/android-arm64.toolchain.cmake" ;;
    *) echo "ERROR: unsupported ABI $ABI"; exit 1 ;;
esac

# foregroundServiceType (API 29+) is required on targetSdk 34+, but the API-22
# android.jar (R1) does not know the attribute. Keep it in the committed
# manifest for arm64/API>=29 builds; strip it when compiling against an old jar.
MF="$APP/src/main/AndroidManifest.xml"
MF_TMP="$APP/src/main/AndroidManifest.xml.gen"
cp "$MF" "$MF_TMP"
if [ "$API" -lt 29 ]; then
    sed -i 's/android:foregroundServiceType="[^"]*"//' "$MF_TMP"
fi
trap 'rm -f "$MF_TMP"' EXIT

rm -rf "$OUT"
mkdir -p "$LIB_OUT" "$OUT/dex" "$OUT/classes" "$OUT/res"
CMAKE_OUT="$ROOT/android/build-cmake"

# ---------------------------------------------------------------------------
# 1. Build libxiaozhi.so
# ---------------------------------------------------------------------------
# Reuse existing MNN / kaldi-native-fbank / kissfft source checkouts if
# provided (the Android build otherwise FetchContent-downloads them).
MNN_SRC="${MNN_SRC:-}"
KNF_SRC="${KNF_SRC:-}"
KISSFFT_SRC="${KISSFFT_SRC:-}"
SRC_ARGS=()
[ -n "$MNN_SRC" ] && SRC_ARGS+=(-DFETCHCONTENT_SOURCE_DIR_MNN="$MNN_SRC")
[ -n "$KNF_SRC" ] && SRC_ARGS+=(-DFETCHCONTENT_SOURCE_DIR_KALDI_NATIVE_FBANK="$KNF_SRC")
[ -n "$KISSFFT_SRC" ] && SRC_ARGS+=(-DFETCHCONTENT_SOURCE_DIR_KISSFFT="$KISSFFT_SRC")

echo "[apk] building libxiaozhi.so ($ABI)..."
rm -rf "$CMAKE_OUT"
cmake -S "$ROOT/android" -B "$CMAKE_OUT" \
    -DCMAKE_TOOLCHAIN_FILE="$TOOLCHAIN_FILE" \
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
    -DXZ_OPENSSL_INCLUDE="$OPENSSL_INC" \
    -DXZ_OPENSSL_SSL_LIB="$OPENSSL_SSL" \
    -DXZ_OPENSSL_CRYPTO_LIB="$OPENSSL_CRYPTO" \
    -DXZ_MINIMP3_INCLUDE="$MINIMP3_INC" \
    -DXZ_ENABLE_LOG_PAGE="${XZ_ENABLE_LOG_PAGE:-OFF}" \
    "${SRC_ARGS[@]}"
cmake --build "$CMAKE_OUT" -j"$(nproc)"
cp "$CMAKE_OUT/libxiaozhi.so" "$LIB_OUT/"
# Ship a *stripped* library. The build output is ~86 MB (it keeps the full
# symbol table, which is what addr2line/debuggerd symbolication needs on the
# host). Android extracts native libs into /data/app on every install, so
# shipping the unstripped file means writing ~86 MB to the eMMC and pulling it
# through page cache on a 490 MB device that already runs near the memory
# limit (that is what made `pm install` hang the whole box). Stripping takes it
# to ~8 MB; keep the unstripped copy in android/build-cmake for crash analysis.
if [ -x "$TOOLCHAIN/bin/llvm-strip" ]; then
    "$TOOLCHAIN/bin/llvm-strip" --strip-unneeded "$LIB_OUT/libxiaozhi.so"
    echo "[apk] stripped libxiaozhi.so: $(du -h "$LIB_OUT/libxiaozhi.so" | cut -f1)"
fi

# libc++_shared: aarch64 keeps the arm64 tripled lib path; armv7 the old one.
CXX_TRIPLET="arm-linux-androideabi"
[ "$ABI" = "arm64-v8a" ] && CXX_TRIPLET="aarch64-linux-android"
cp "$TOOLCHAIN/sysroot/usr/lib/$CXX_TRIPLET/libc++_shared.so" "$LIB_OUT/"

# ---------------------------------------------------------------------------
# 1b. Package bundled assets: wake-word model + VAD model + local prompts +
#     default config. The app extracts these into its data dir on first run, so
#     no manual copy is needed after install.
# ---------------------------------------------------------------------------
echo "[apk] packaging assets (models + prompts + config)..."
ASSETS="$APP/src/main/assets"
rm -rf "$ASSETS"
mkdir -p "$ASSETS/models" "$ASSETS/prompts"
if [ ! -d "$ROOT/models/kws-zipformer-wenetspeech-3.3M-MNN" ] \
    || [ ! -f "$ROOT/models/silero_vad.mnn" ]; then
    echo "ERROR: models missing; run scripts/fetch_models.sh first"
    exit 1
fi
cp -r "$ROOT/models/kws-zipformer-wenetspeech-3.3M-MNN" "$ASSETS/models/"
cp "$ROOT/models/silero_vad.mnn" "$ASSETS/models/"
# Device-side prompts (wake "在的" / "网络未连接" / timer chime), 16k mono WAV.
cp "$ROOT"/prompts/*.wav "$ASSETS/prompts/"
# 4-mic root helper (started via su by the native engine for capture_backend
# "uni4mic"). Extracted to the app data dir and chmod +x on launch.
echo "[apk] building uni4mic_helper..."
HELPER_CC="$TOOLCHAIN/bin/armv7a-linux-androideabi${API}-clang"
[ "$ABI" = "arm64-v8a" ] && HELPER_CC="$TOOLCHAIN/bin/aarch64-linux-android${API}-clang"
"$HELPER_CC" -O2 -o "$ASSETS/uni4mic_helper" "$ROOT/tools/uni4mic_helper.c" -ldl
cat > "$ASSETS/config.json" << EOF
{
  "server_url": "ws://192.168.9.100:8001/xiaozhi/v1/",
  "token": "",
  "device_id": "",
  "client_id": "",
  "wake_word": "天猫精灵",
  "protocol_version": 1,
  "sample_rate": 16000,
  "playback_rate": 44100,
  "max_volume": 70,
  "frame_duration_ms": 60,
  "use_aec": false,
  "use_ns": true,
  "helper_aec": false,
  "full_duplex": true,
  "barge_in": false,
  "session_idle_timeout_s": 8,
  "continuous_mode": "followup",
  "first_turn_window_ms": 10000,
  "followup_window_ms": 8000,
  "uplink_vad_gate": true,
  "uplink_open_ms": 300,
  "uplink_preroll_ms": 500,
  "uplink_max_turn_ms": 15000,
  "use_audio": true,
  "mic_gain": 6,
  "vad_pre_gate_db": -50,
  "vad_threshold": 0.25,
  "kws_preroll_frames": 10,
  "aec_render_delay_ms": 670,
  "tx_resume_guard_ms": 400,
  "capture_backend": "${CAPTURE_BACKEND}"
}
EOF

# ---------------------------------------------------------------------------
# 2. Compile resources
# ---------------------------------------------------------------------------
echo "[apk] compiling resources..."
aapt2 compile --dir "$APP/src/main/res" -o "$OUT/res/"
aapt2 link -o "$OUT/base.apk" \
    -I "$ANDROID_JAR" \
    --manifest "$MF_TMP" \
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
d8 --release --min-api $API --lib "$ANDROID_JAR" \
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
