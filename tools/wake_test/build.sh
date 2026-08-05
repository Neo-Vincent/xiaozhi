#!/usr/bin/env bash
# Build + (optionally) install the wake-word test APK.
#
# Reuses the same toolchain as scripts/build_apk.sh and tools/aec_calib/build.sh.
# Pass -a <ndk>, -b <build-tools>, -j <android.jar>. Set ADB= to install.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
TOOL="$ROOT/tools/wake_test"
NDK="${ANDROID_NDK:-${ANDROID_NDK_HOME:-}}"
BT="${ANDROID_BUILD_TOOLS:-/home/neo/android-14}"
ANDROID_JAR="${ANDROID_PLATFORM_JAR:-/home/neo/android-5.1.1/android.jar}"
ABI=armeabi-v7a
API=22

while getopts "a:b:j:" opt; do
    case "$opt" in
        a) NDK="$OPTARG" ;;
        b) BT="$OPTARG" ;;
        j) ANDROID_JAR="$OPTARG" ;;
    esac
done

if [ -z "$NDK" ] || [ ! -d "$NDK" ]; then
    echo "ERROR: NDK not found (ANDROID_NDK or -a)"
    exit 1
fi

TOOLCHAIN="$NDK/toolchains/llvm/prebuilt/linux-x86_64"
export PATH="$TOOLCHAIN/bin:$BT:$PATH"
export ANDROID_NDK="$NDK"

OUT="$TOOL/out"
CMAKE_OUT="$TOOL/build-cmake"
rm -rf "$OUT" "$CMAKE_OUT"
mkdir -p "$OUT/lib/$ABI" "$OUT/dex" "$OUT/classes" "$OUT/assets/models"

# 1. Build libwake_test.so
cmake -S "$TOOL" -B "$CMAKE_OUT" \
    -DCMAKE_TOOLCHAIN_FILE="$ROOT/cmake/android-armv7.toolchain.cmake" \
    -DANDROID_NDK="$NDK" \
    -DANDROID_ABI="$ABI" \
    -DANDROID_PLATFORM="android-$API" \
    -DANDROID_STL=c++_shared \
    -DXZ_SRC_DIR="$ROOT/src" \
    -DXZ_THIRD_PARTY_DIR="$ROOT/third_party" \
    -DXZ_SHERPA_INCLUDE="$ROOT/third_party/sherpa-onnx" \
    -DXZ_SHERPA_LIB="$ROOT/third_party/sherpa-android/$ABI/libsherpa-onnx-c-api.so"
cmake --build "$CMAKE_OUT" -j"$(nproc)"
cp "$CMAKE_OUT/libwake_test.so" "$OUT/lib/$ABI/"

# Dependent .so (sherpa c-api + onnxruntime + libc++_shared).
cp "$ROOT/third_party/sherpa-android/$ABI/libsherpa-onnx-c-api.so" "$OUT/lib/$ABI/"
cp "$ROOT/third_party/sherpa-android/$ABI/libsherpa-onnx-cxx-api.so" "$OUT/lib/$ABI/"
cp "$ROOT/third_party/sherpa-android/$ABI/libonnxruntime.so" "$OUT/lib/$ABI/"
cp "$TOOLCHAIN/sysroot/usr/lib/arm-linux-androideabi/libc++_shared.so" "$OUT/lib/$ABI/"

# 2. Bundle the wake-word model as assets (extracted to files/ on first run).
MODEL="sherpa-onnx-kws-zipformer-wenetspeech-3.3M-2024-01-01"
if [ ! -d "$ROOT/models/$MODEL" ]; then
    echo "ERROR: KWS model missing; run scripts/fetch_models.sh first"
    exit 1
fi
cp -r "$ROOT/models/$MODEL" "$OUT/assets/models/"
rm -rf "$OUT/assets/models/$MODEL/test_wavs"
cp "$ROOT/models/silero_vad.onnx" "$OUT/assets/models/"

# 3. Link manifest + package assets.
aapt2 link -o "$OUT/base.apk" \
    -I "$ANDROID_JAR" \
    --manifest "$TOOL/AndroidManifest.xml" \
    -A "$OUT/assets" \
    --java "$OUT/classes" \
    --auto-add-overlay

# 4. Compile Java + dex.
javac -source 7 -target 7 -bootclasspath "$ANDROID_JAR" \
    -d "$OUT/classes" \
    "$TOOL/java/com/xiaozhi/waketest/MainActivity.java"
d8 --release --min-api 22 --lib "$ANDROID_JAR" \
    --output "$OUT/dex" \
    $(find "$OUT/classes" -name "*.class")

# 5. Package + align + sign.
cp "$OUT/dex/classes.dex" "$OUT/classes.dex"
(cd "$OUT" && zip -q -r base.apk classes.dex lib)
zipalign -f 4 "$OUT/base.apk" "$OUT/aligned.apk"
KS="$ROOT/android/debug.keystore"
apksigner sign --ks "$KS" --ks-pass pass:android \
    --key-pass pass:android --out "$OUT/wake_test.apk" "$OUT/aligned.apk"

echo
echo "=== Wake-test APK ready: $OUT/wake_test.apk ==="

if [ -n "${ADB:-}" ]; then
    "$ADB" connect "${R1_IP:-192.168.9.237:5555}" >/dev/null 2>&1 || true
    "$ADB" -s "${R1_IP:-192.168.9.237:5555}" push "$OUT/wake_test.apk" /data/local/tmp/xz/
    "$ADB" -s "${R1_IP:-192.168.9.237:5555}" shell "su -c 'pm uninstall com.xiaozhi.waketest'" >/dev/null 2>&1 || true
    "$ADB" -s "${R1_IP:-192.168.9.237:5555}" shell "su -c 'pm install /data/local/tmp/xz/wake_test.apk'"
    echo "Install ok. Launch: adb shell am start -n com.xiaozhi.waketest/.MainActivity"
fi
