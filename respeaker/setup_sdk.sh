#!/usr/bin/env bash
# Fetch and unpack the build prerequisites for the ReSpeaker port WITHOUT root.
#
# On the ReSpeaker Debian image the dev packages are available from the Seeed
# apt repo (librespeaker-dev) and the Debian mirror (libopus-dev). We download
# the .deb files and extract them into an unprivileged prefix instead of
# installing them, so no sudo is needed.
#
# Usage: ./setup_sdk.sh
# Env:   XZ_SDK   target prefix (default: $HOME/xz-sdk/root)
set -euo pipefail

SDK="${XZ_SDK:-$HOME/xz-sdk/root}"
WORK="${XZ_SDK_WORK:-$HOME/xz-sdk}"
mkdir -p "$SDK" "$WORK/debs"
cd "$WORK/debs"

echo "[sdk] downloading librespeaker-dev libopus-dev ..."
apt-get download librespeaker-dev libopus-dev

echo "[sdk] extracting into $SDK"
for d in librespeaker-dev_*.deb libopus-dev_*.deb; do
    [ -f "$d" ] && dpkg-deb -x "$d" "$SDK"
done

echo "[sdk] headers:"
ls -la "$SDK/usr/include/respeaker/respeaker.h" \
       "$SDK/usr/include/opus/opus.h"
echo "[sdk] runtime libs (system):"
ls -la /usr/lib/arm-linux-gnueabihf/librespeaker.so.2 \
       /usr/lib/arm-linux-gnueabihf/libsnowboy.so
echo "[sdk] done"