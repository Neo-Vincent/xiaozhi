#!/usr/bin/env bash
# Assemble the ReSpeaker board's third-party headers/libs on the host so the
# whole xiaozhi_cli can be CROSS-COMPILED (GCC 6.3) instead of built on the
# board.
#
# The toolchain sysroot (toolchain/gcc6) supplies glibc 2.24 / libstdc++ 6.3;
# this adds the board-specific pieces needed to link: librespeaker + snowboy,
# ALSA, OpenSSL (static), libz, and the opus/respeaker headers.
#
# Env:
#   BOARD   ssh target          (default neo@192.168.9.101)
#   DEST    sysroot dir         (default <repo>/toolchain/board-sysroot)
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
BOARD="${BOARD:-neo@192.168.9.101}"
DEST="${DEST:-$ROOT/toolchain/board-sysroot}"

echo "[sysroot] assembling board sysroot from $BOARD into $DEST"
mkdir -p "$DEST"

# The SDK (librespeaker-dev + libopus-dev) is extracted on the board by
# setup_sdk.sh into ~/xz-sdk/root; extract it now if it is not there yet.
if ! ssh "$BOARD" "[ -d ~/xz-sdk/root/usr/include/respeaker ]"; then
    echo "[sysroot] extracting librespeaker-dev/libopus-dev on the board"
    ssh "$BOARD" "bash -s" < "$ROOT/respeaker/setup_sdk.sh"
fi

# 1. respeaker/opus headers + libopus.a + librespeaker.so symlink.
ssh "$BOARD" "tar -C ~/xz-sdk/root -cf - usr/include usr/lib" | tar -C "$DEST" -xf -

# 2. board system headers/libs we link against.
ssh "$BOARD" "tar -C / -cf - \
    usr/include/alsa usr/include/openssl \
    usr/lib/arm-linux-gnueabihf/libasound.so \
    usr/lib/arm-linux-gnueabihf/libasound.so.2 \
    usr/lib/arm-linux-gnueabihf/libasound.so.2.0.0 \
    usr/lib/arm-linux-gnueabihf/librespeaker.so.2 \
    usr/lib/arm-linux-gnueabihf/librespeaker.so.2.1.2 \
    usr/lib/arm-linux-gnueabihf/libsnowboy.so \
    usr/lib/arm-linux-gnueabihf/libz.a \
    usr/local/lib/libssl.a usr/local/lib/libcrypto.a \
    usr/local/include/openssl" | tar -C "$DEST" -xf -

echo "[sysroot] done:"
find "$DEST/usr/lib/arm-linux-gnueabihf" -maxdepth 1 \( -name 'librespeaker*' -o -name 'libsnowboy*' -o -name 'libasound*' -o -name 'libopus.a' \) -printf '  %f\n' | sort