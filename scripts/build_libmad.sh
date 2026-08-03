#!/usr/bin/env bash
# Build libmad (MP3 decoder) for host (Linux) and Android ARMv7.
# Host build installs into third_party/mad-prefix; ARM build into
# third_party/mad-android/armeabi-v7a.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
SRC="$ROOT/third_party/libmad-src"
MODE="${1:-host}"

if [ ! -d "$SRC" ]; then
    echo "Downloading libmad 0.15.1b..."
    mkdir -p "$ROOT/third_party"
    curl -L -o /tmp/mad.tar.gz \
        "https://sourceforge.net/projects/mad/files/libmad/0.15.1b/libmad-0.15.1b.tar.gz/download"
    tar xzf /tmp/mad.tar.gz -C "$ROOT/third_party"
    mv "$ROOT/third_party/libmad-0.15.1b" "$SRC"
    # -fforce-mem was removed in gcc 4.3+; drop it from configure.
    sed -i 's/-fforce-mem//g' "$SRC/configure"
fi

cd "$SRC"

if [ "$MODE" = "host" ]; then
    PREFIX="$ROOT/third_party/mad-prefix"
    rm -rf build-host && mkdir -p build-host
    cd build-host
    ../configure --prefix="$PREFIX" --disable-shared --enable-static CFLAGS="-O2"
    make -j"$(nproc)"
    make install
    echo "libmad host installed to $PREFIX"
elif [ "$MODE" = "android" ]; then
    NDK="${ANDROID_NDK:-${ANDROID_NDK_HOME:-}}"
    if [ -z "$NDK" ]; then
        echo "ERROR: ANDROID_NDK not set"
        exit 1
    fi
    TOOLCHAIN="$NDK/toolchains/llvm/prebuilt/linux-x86_64"
    export PATH="$TOOLCHAIN/bin:$PATH"
    CC="$TOOLCHAIN/bin/armv7a-linux-androideabi22-clang"
    AR="$TOOLCHAIN/bin/llvm-ar"
    RANLIB="$TOOLCHAIN/bin/llvm-ranlib"
    PREFIX="$ROOT/third_party/mad-android/armeabi-v7a"
    rm -rf build-android && mkdir -p build-android
    cd build-android
    # Use -O2, force portable C fixed-point (--enable-fpm=default) so
    # configure selects FPM_DEFAULT instead of the ARM inline-asm path that
    # clang rejects, and build ARM (not Thumb) code so lld can resolve the
    # R_ARM_THM_CALL interworking for layer3.o's III_imdct_l symbol.
    ../configure --host=armv7a-linux-androideabi --prefix="$PREFIX" \
        --disable-shared --enable-static --enable-fpm=default \
        CC="$CC" AR="$AR" RANLIB="$RANLIB" \
        CFLAGS="-O2 -marm"
    # Replace the fragile -O optimization flags with -O2 in the generated Makefile.
    sed -i 's/-fforce-addr -fthread-jumps -fcse-follow-jumps -fcse-skip-blocks -fexpensive-optimizations -fregmove -fschedule-insns2 -fstrength-reduce//g' Makefile
    make -j"$(nproc)"
    make install
    echo "libmad android installed to $PREFIX"
else
    echo "usage: $0 [host|android]"
    exit 1
fi
