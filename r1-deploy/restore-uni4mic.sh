#!/usr/bin/env bash
# Restore the stock 4-mic array HAL on the Phicomm R1.
# Undoes patch_uni4mic.sh. Uses the device-side backup if present, otherwise
# the stock copy bundled in this directory.
#
# Usage:
#   ADB=/path/to/adb R1_IP=192.168.9.237:5555 ./restore-uni4mic.sh
set -euo pipefail

ADB="${ADB:-adb}"
R1_IP="${R1_IP:-192.168.9.237:5555}"
DEST=/data/local/tmp/xz
HERE="$(cd "$(dirname "$0")" && pwd)"
STOCK="$HERE/libuni4michal.so.stock"

connect() { "$ADB" -s "$R1_IP" "$@"; }

"$ADB" connect "$R1_IP" >/dev/null 2>&1 || true
connect shell "su -c 'mkdir -p $DEST'"

echo "== staging stock lib =="
if connect shell "su -c 'test -f $DEST/libuni4michal.so.orig'"; then
    echo "using device backup $DEST/libuni4michal.so.orig"
    connect shell "su -c 'cp $DEST/libuni4michal.so.orig $DEST/libuni4michal.so.stock'"
else
    echo "using bundled $STOCK"
    connect push "$STOCK" "$DEST/libuni4michal.so.stock" >/dev/null
fi

echo "== restore (remount rw -> install -> remount ro) =="
connect shell "su -c 'mount -o rw,remount /system'"
connect shell "su -c 'cp $DEST/libuni4michal.so.stock /system/lib/libuni4michal.so && chmod 644 /system/lib/libuni4michal.so && chown root:root /system/lib/libuni4michal.so && sync'"
connect shell "su -c 'mount -o ro,remount /system'"

echo "== restart mediaserver =="
connect shell "su -c 'setprop ctl.restart media'"
sleep 6

echo "restored to stock. The UNI_4MIC flood will return (it is firmware stock behavior)."
