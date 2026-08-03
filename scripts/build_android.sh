#!/usr/bin/env bash
# Cross-build xiaozhi-cli for Android ARMv7 (armeabi-v7a), target: Phicomm R1.
#
# Prerequisites:
#   - Android NDK installed, exported as ANDROID_NDK (or -a <path>)
#   - On the host: meson + ninja (for webrtc-audio-processing)
#   - ADB device connected (for pulling /system/lib libs) OR set R1_ROOT
#
# Builds:
#   libopus          -> third_party/opus-android/armeabi-v7a
#   webrtc-apm v1.3  -> third_party/webrtc-apm-android/armeabi-v7a
#   sherpa-onnx      -> prebuilt .so from official v1.13.4 android release
#   xiaozhi_cli      -> build-android/xiaozhi_cli
#
# Audio: uses ALSA backend, linking against the device's /system/lib/libasound.so.
# TLS:   links against the device's /system/lib/libssl.so + libcrypto.so.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
ABI="armeabi-v7a"
API=22
NDK="${ANDROID_NDK:-${ANDROID_NDK_HOME:-}}"
ADB="${ADB:-adb}"
R1_IP="${R1_IP:-192.168.9.237:5555}"

usage() {
    echo "Usage: $0 [options]"
    echo "  -a <ndk>   Android NDK path (default: \$ANDROID_NDK)"
    echo "  -d <dev>   adb device (default: 192.168.9.237:5555)"
    echo "  -h         help"
    exit 0
}

while getopts "a:d:h" opt; do
    case "$opt" in
        a) NDK="$OPTARG" ;;
        d) R1_IP="$OPTARG" ;;
        h) usage ;;
        *) usage ;;
    esac
done

if [ -z "$NDK" ] || [ ! -d "$NDK" ]; then
    echo "ERROR: Android NDK not found. Set ANDROID_NDK or pass -a <ndk>."
    exit 1
fi

HOST_TAG="linux-x86_64"
TOOLCHAIN="$NDK/toolchains/llvm/prebuilt/$HOST_TAG"
if [ ! -d "$TOOLCHAIN" ]; then
    echo "ERROR: no $HOST_TAG toolchain in NDK: $NDK"
    exit 1
fi
export PATH="$TOOLCHAIN/bin:$PATH"
CC="$TOOLCHAIN/bin/armv7a-linux-androideabi${API}-clang"
CXX="$TOOLCHAIN/bin/armv7a-linux-androideabi${API}-clang++"

mkdir -p "$ROOT/third_party"

# ---------------------------------------------------------------------------
# 0. OpenSSL 3.x (static) for TLS, and device system libs for ALSA
# ---------------------------------------------------------------------------
ALSA_PREFIX="$ROOT/third_party/alsa-prefix"
if [ ! -f "$ALSA_PREFIX/lib/libasound.so" ]; then
    echo "[android] pulling device system libs..."
    mkdir -p "$ALSA_PREFIX/lib" "$ALSA_PREFIX/include"
    cp -r /usr/include/alsa "$ALSA_PREFIX/include/"
    "$ADB" connect "$R1_IP" >/dev/null 2>&1 || true
    "$ADB" -s "$R1_IP" pull /system/lib/libasound.so "$ALSA_PREFIX/lib/libasound.so" >/dev/null
fi

# OpenSSL 3.x static for ARMv7 (avoids system libssl ABI issues on Android 5.1).
OPENSSL_PREFIX="$ROOT/third_party/openssl-android/$ABI"
if [ ! -f "$OPENSSL_PREFIX/lib/libssl.a" ]; then
    echo "[android] building OpenSSL 3.x for $ABI..."
    OSSL_SRC="$ROOT/third_party/openssl-src"
    if [ ! -d "$OSSL_SRC" ]; then
        curl -L -o /tmp/ossl3.tgz "https://github.com/openssl/openssl/releases/download/openssl-3.0.13/openssl-3.0.13.tar.gz"
        tar xzf /tmp/ossl3.tgz -C "$ROOT/third_party"
        mv "$ROOT/third_party/openssl-3.0.13" "$OSSL_SRC"
    fi
    cd "$OSSL_SRC"
    export ANDROID_NDK_ROOT="$NDK"
    export PATH="$TOOLCHAIN/bin:$PATH"
    ./Configure android-arm -D__ANDROID_API__="$API" \
        --prefix="$OPENSSL_PREFIX" no-shared no-tests
    make -j"$(nproc)" && make install_sw
fi

# ---------------------------------------------------------------------------
# 1. libopus
# ---------------------------------------------------------------------------
OPUS_PREFIX="$ROOT/third_party/opus-android/$ABI"
if [ ! -f "$OPUS_PREFIX/lib/libopus.a" ]; then
    echo "[android] building libopus..."
    OPUS_SRC="$ROOT/third_party/opus-src"
    if [ ! -d "$OPUS_SRC" ]; then
        curl -L -o /tmp/opus.tgz "https://github.com/xiph/opus/releases/download/v1.4/opus-1.4.tar.gz"
        tar xzf /tmp/opus.tgz -C "$ROOT/third_party"
        mv "$ROOT/third_party/opus-1.4" "$OPUS_SRC"
    fi
    cd "$OPUS_SRC"
    make distclean >/dev/null 2>&1 || true
    ./configure --host=armv7a-linux-androideabi \
        --prefix="$OPUS_PREFIX" --disable-shared --enable-static \
        CC="$CC" CXX="$CXX" \
        CFLAGS="-O2 -mfpu=neon -mfloat-abi=softfp" \
        LDFLAGS="-static-libstdc++"
    make -j"$(nproc)" && make install
fi

# ---------------------------------------------------------------------------
# 2. webrtc-audio-processing v1.3 (AEC3) via meson
# ---------------------------------------------------------------------------
WAP_PREFIX="$ROOT/third_party/webrtc-apm-android/$ABI"
if [ ! -f "$WAP_PREFIX/lib/libwebrtc-audio-processing-1.a" ]; then
    echo "[android] building webrtc-audio-processing v1.3..."
    WAP_SRC="$ROOT/third_party/webrtc-audio-processing"
    if [ ! -d "$WAP_SRC" ]; then
        curl -L -o /tmp/wap.tgz "https://gitlab.freedesktop.org/pulseaudio/webrtc-audio-processing/-/archive/v1.3/webrtc-audio-processing-v1.3.tar.gz"
        tar xzf /tmp/wap.tgz -C "$ROOT/third_party"
        mv "$ROOT/third_party/webrtc-audio-processing-v1.3" "$WAP_SRC"
    fi
    WAP_BUILD="$ROOT/third_party/webrtc-apm-android-build"
    rm -rf "$WAP_BUILD" && mkdir -p "$WAP_BUILD"
    cat > /tmp/wap-cross.ini <<EOF
[binaries]
c = '${CC}'
cpp = '${CXX}'
ar = '${TOOLCHAIN}/bin/llvm-ar'
strip = '${TOOLCHAIN}/bin/llvm-strip'
llvm-config = '${TOOLCHAIN}/bin/llvm-config'

[built-in options]
c_args = ['-D_FILE_OFFSET_BITS=64', '-D_LARGEFILE64_SOURCE', '-D_GNU_SOURCE', '-include', '${ROOT}/cmake/compat_fseeko.h']
cpp_args = ['-D_FILE_OFFSET_BITS=64', '-D_LARGEFILE64_SOURCE', '-D_GNU_SOURCE', '-include', '${ROOT}/cmake/compat_fseeko.h']

[host_machine]
system = 'android'
cpu_family = 'arm'
cpu = 'armv7'
endian = 'little'
EOF
    meson setup "$WAP_BUILD" "$WAP_SRC" \
        --cross-file /tmp/wap-cross.ini \
        --prefix="$WAP_PREFIX" \
        --buildtype=release \
        -Ddefault_library=static
    meson compile -C "$WAP_BUILD"
    meson install -C "$WAP_BUILD"
fi

# ---------------------------------------------------------------------------
# 3. sherpa-onnx prebuilt android libs
# ---------------------------------------------------------------------------
# 3. sherpa-onnx libs (known-good for Android 5.1 / R1)
#    - onnxruntime from v1.9.15 (legacy DT_HASH, loads on old linker)
#    - C API from v1.12.21 (has SherpaOnnxCreateKeywordSpotter)
# ---------------------------------------------------------------------------
SHERPA_LIBDIR="$ROOT/third_party/sherpa-android/$ABI"
SHERPA_LIBDIR_EXPECTED="10739204"   # v1.9.15 libonnxruntime.so size
if [ ! -f "$SHERPA_LIBDIR/libsherpa-onnx-c-api.so" ] || \
   [ "$(stat -c%s "$SHERPA_LIBDIR/libonnxruntime.so" 2>/dev/null)" != "$SHERPA_LIBDIR_EXPECTED" ]; then
    echo "[android] fetching sherpa-onnx libs (onnx v1.9.15 + c-api v1.12.21)..."
    mkdir -p "$SHERPA_LIBDIR"
    curl -L -o /tmp/sherpa-old.tar.bz2 \
        "https://github.com/k2-fsa/sherpa-onnx/releases/download/v1.9.15/sherpa-onnx-v1.9.15-android.tar.bz2"
    rm -rf /tmp/sherpa-old && mkdir -p /tmp/sherpa-old
    tar xjf /tmp/sherpa-old.tar.bz2 -C /tmp/sherpa-old
    cp /tmp/sherpa-old/jniLibs/$ABI/libonnxruntime.so "$SHERPA_LIBDIR/"

    curl -L -o /tmp/sherpa-112.tar.bz2 \
        "https://github.com/k2-fsa/sherpa-onnx/releases/download/v1.12.21/sherpa-onnx-v1.12.21-android.tar.bz2"
    rm -rf /tmp/sherpa-112 && mkdir -p /tmp/sherpa-112
    tar xjf /tmp/sherpa-112.tar.bz2 -C /tmp/sherpa-112
    cp /tmp/sherpa-112/jniLibs/$ABI/libsherpa-onnx-c-api.so "$SHERPA_LIBDIR/"
    cp /tmp/sherpa-112/jniLibs/$ABI/libsherpa-onnx-cxx-api.so "$SHERPA_LIBDIR/"
fi

# ---------------------------------------------------------------------------
# 4. Build xiaozhi_cli
# ---------------------------------------------------------------------------
echo "[android] configuring xiaozhi_cli..."
cmake -B "$ROOT/build-android" \
    -DCMAKE_TOOLCHAIN_FILE="$ROOT/cmake/android-armv7.toolchain.cmake" \
    -DANDROID_NDK="$NDK" \
    -DANDROID_ABI="$ABI" \
    -DANDROID_PLATFORM="android-$API" \
    -DANDROID_STL=c++_shared \
    -DOPUS_INCLUDE_DIR="$OPUS_PREFIX/include/opus" \
    -DOPUS_LIBRARY="$OPUS_PREFIX/lib/libopus.a" \
    -DWEBRTC_APM_INCLUDE_DIR="$WAP_PREFIX/include/webrtc-audio-processing-1" \
    -DWEBRTC_APM_ABSL_INCLUDE_DIR="$WAP_PREFIX/include" \
    -DWEBRTC_APM_LIBRARY="$WAP_PREFIX/lib/libwebrtc-audio-processing-1.a" \
    -DALSA_INCLUDE_DIR="$ALSA_PREFIX/include" \
    -DALSA_LIBRARY="$ALSA_PREFIX/lib/libasound.so" \
    -DOPENSSL_INCLUDE_DIR="$OPENSSL_PREFIX/include" \
    -DOPENSSL_SSL_LIBRARY="$OPENSSL_PREFIX/lib/libssl.a" \
    -DOPENSSL_CRYPTO_LIBRARY="$OPENSSL_PREFIX/lib/libcrypto.a" \
    -DSHERPA_INCLUDE_DIR="$ROOT/third_party/sherpa-onnx" \
    -DSHERPA_LIBRARY="$SHERPA_LIBDIR/libsherpa-onnx-c-api.so" \
    -DXZ_BUILD_WAKE_WORD=ON \
    -DXZ_USE_ALSA=ON \
    -DXZ_USE_OPENSL=OFF \
    "$ROOT"

cmake --build "$ROOT/build-android" -j"$(nproc)"

echo
echo "=== Build complete ==="
echo "Binary: $ROOT/build-android/xiaozhi_cli"
