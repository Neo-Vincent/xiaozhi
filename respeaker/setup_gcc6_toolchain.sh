#!/usr/bin/env bash
# Set up a GCC 6.3.0 arm-linux-gnueabihf CROSS toolchain that matches the
# ReSpeaker Core v2 board exactly (Debian 9 stretch, glibc 2.24,
# libstdc++ GLIBCXX_3.4.22). Cross-built objects then link/run on the board
# without the glibc/libstdc++ version skew you get from a modern (GCC 13)
# toolchain (which references e.g. __libc_single_threaded, glibc 2.32+).
#
# The packages are pulled from the Debian stretch archive and extracted (no
# root) into a prefix. Reproducible; used by respeaker/build_kws_mnn.sh.
#
# Usage:
#   ./respeaker/setup_gcc6_toolchain.sh          # -> <repo>/toolchain/gcc6
#   XC6=/somewhere ./respeaker/setup_gcc6_toolchain.sh
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
XC6="${XC6:-$ROOT/toolchain/gcc6}"
CACHE="${XC6_CACHE:-$ROOT/toolchain/deb-cache}"
ARCHIVE="${DEBIAN_ARCHIVE:-http://archive.debian.org/debian}"

GCC_POOL="$ARCHIVE/pool/main/g/gcc-6-cross"
BASE_POOL="$ARCHIVE/pool/main/c/cross-toolchain-base"
BINUTILS_POOL="$ARCHIVE/pool/main/b/binutils"

PKGS=(
    "$BINUTILS_POOL/binutils-arm-linux-gnueabihf_2.28-5_amd64.deb"
    "$GCC_POOL/gcc-6-arm-linux-gnueabihf-base_6.3.0-18cross1_amd64.deb"
    "$GCC_POOL/cpp-6-arm-linux-gnueabihf_6.3.0-18cross1_amd64.deb"
    "$GCC_POOL/gcc-6-arm-linux-gnueabihf_6.3.0-18cross1_amd64.deb"
    "$GCC_POOL/g++-6-arm-linux-gnueabihf_6.3.0-18cross1_amd64.deb"
    "$GCC_POOL/libgcc-6-dev-armhf-cross_6.3.0-18cross1_all.deb"
    "$GCC_POOL/libstdc++-6-dev-armhf-cross_6.3.0-18cross1_all.deb"
    "$GCC_POOL/libgcc1-armhf-cross_6.3.0-18cross1_all.deb"
    "$GCC_POOL/libstdc++6-armhf-cross_6.3.0-18cross1_all.deb"
    "$GCC_POOL/libatomic1-armhf-cross_6.3.0-18cross1_all.deb"
    "$BASE_POOL/libc6-dev-armhf-cross_2.24-10cross1_all.deb"
    "$BASE_POOL/libc6-armhf-cross_2.24-10cross1_all.deb"
    "$BASE_POOL/linux-libc-dev-armhf-cross_4.9.25-1cross1_all.deb"
    # Host-side shared libs the GCC 6 driver itself needs (modern Ubuntu ships
    # newer sonames: libisl.so.23 / libmpfr.so.6).
    "$ARCHIVE/pool/main/i/isl/libisl15_0.18-1_amd64.deb"
    "$ARCHIVE/pool/main/m/mpfr4/libmpfr4_3.1.5-1_amd64.deb"
)

mkdir -p "$CACHE" "$XC6"
for url in "${PKGS[@]}"; do
    deb="$CACHE/$(basename "$url")"
    if [ ! -s "$deb" ]; then
        echo "[gcc6] downloading $(basename "$url")"
        curl -fL --retry 3 -o "$deb" "$url"
    fi
    dpkg-deb -x "$deb" "$XC6"
done

echo "[gcc6] toolchain in $XC6"
ls -la "$XC6/usr/bin/"*arm-linux-gnueabihf-gcc-6 \
       "$XC6/usr/bin/"*arm-linux-gnueabihf-g++-6 2>/dev/null || true
echo "[gcc6] sysroot glibc:"
ls "$XC6/usr/arm-linux-gnueabihf/lib/libc.so.6" 2>/dev/null || \
    ls "$XC6/lib/arm-linux-gnueabihf/libc.so.6" 2>/dev/null || true