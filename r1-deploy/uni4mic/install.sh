#!/usr/bin/env bash
# Install the R1 4-mic capture helper (root) so the xiaozhi app can use the
# on-device Unisound beamforming. Deploys the helper to /data/adb/uni4mic/ and a
# Magisk service.d boot script that starts it as root. See ./README.md.
#
# Usage:
#   ANDROID_NDK=/path/to/ndk ADB=adb R1_IP=192.168.9.238:5555 ./install.sh
set -euo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"          # xiaozhi-cli/
ADB="${ADB:-adb}"
R1_IP="${R1_IP:-192.168.9.238:5555}"
NDK="${ANDROID_NDK:-${ANDROID_NDK_HOME:-}}"
PORT="${UNI4MIC_PORT:-12800}"
DEST=/data/adb/uni4mic
BUILD="$ROOT/build-android/uni4mic_helper"

connect() { "$ADB" -s "$R1_IP" "$@"; }

# 1) Build the helper if needed.
if [ ! -x "$BUILD" ]; then
    if [ -z "$NDK" ]; then
        echo "ERROR: set ANDROID_NDK (helper not built at $BUILD)" >&2
        exit 1
    fi
    CC="$NDK/toolchains/llvm/prebuilt/linux-x86_64/bin/armv7a-linux-androideabi22-clang"
    mkdir -p "$(dirname "$BUILD")"
    echo "[uni4mic] building helper..."
    "$CC" -O2 -o "$BUILD" "$ROOT/tools/uni4mic_helper.c" -ldl
fi

connect connect "$R1_IP" >/dev/null 2>&1 || true

# /data/adb is root-only, so adb push (shell uid) cannot write there directly:
# stage in /data/local/tmp and copy into place via su.
echo "[uni4mic] deploying helper to $DEST ..."
connect push "$BUILD" "/data/local/tmp/uni4mic_helper" >/dev/null
connect shell "su -c 'mkdir -p $DEST'"
connect shell "su -c 'cp /data/local/tmp/uni4mic_helper $DEST/uni4mic_helper'"
connect shell "su -c 'chmod 755 $DEST/uni4mic_helper'"
connect shell "rm -f /data/local/tmp/uni4mic_helper"

echo "[uni4mic] writing service.d boot script ..."
TMP="$(mktemp)"
cat > "$TMP" <<EOF
#!/system/bin/sh
# Supervise the R1 4-mic helper (started by Magisk at boot as root).
while true; do
    $DEST/uni4mic_helper $PORT -f
    sleep 2
done
EOF
connect push "$TMP" "/data/local/tmp/uni4mic.sh" >/dev/null
rm -f "$TMP"
connect shell "su -c 'mkdir -p /data/adb/service.d'"
connect shell "su -c 'cp /data/local/tmp/uni4mic.sh /data/adb/service.d/uni4mic.sh'"
connect shell "su -c 'chmod 755 /data/adb/service.d/uni4mic.sh'"
connect shell "rm -f /data/local/tmp/uni4mic.sh"

echo "[uni4mic] starting now ..."
# Start the helper (it daemonizes itself via fork+setsid, so it survives this
# adb shell). At boot the service.d script above supervises the same helper.
connect shell "su -c 'killall uni4mic_helper 2>/dev/null'"
connect shell "su -c '$DEST/uni4mic_helper $PORT'"
sleep 3
connect shell "su -c 'for p in /proc/[0-9]*; do c=\$(cat \$p/comm 2>/dev/null); [ \"\$c\" = uni4mic_helper ] && echo helper pid \${p#/proc/}; done'"

echo
echo "done. Set capture_backend=\"uni4mic\" in the app config and restart the app."
echo "rollback: su -c 'rm -rf $DEST /data/adb/service.d/uni4mic.sh'"
