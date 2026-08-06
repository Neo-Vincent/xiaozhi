#!/usr/bin/env bash
# Deploy + start the led_driver root daemon on the Phicomm R1.
#
# led_driver owns the sysfs LED write (/sys/class/leds/multi_leds0/led_color)
# which SELinux forbids the app domain from touching. It must run as root, so it
# is started via su (magisk). The app/CLI talk to it over loopback TCP on port
# 17482 and never need root themselves.
#
# Also installs a magisk boot script (service.d) so the daemon auto-starts after
# a reboot.
#
# Usage: scripts/deploy_led_driver.sh
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
ADB="${ADB:-adb}"
R1_IP="${R1_IP:-192.168.9.237:5555}"
DEST=/data/local/tmp/xz
DRIVER="$ROOT/build-android/led_driver"

if [ ! -f "$DRIVER" ]; then
    echo "ERROR: $DRIVER not found; run scripts/build_android.sh first" >&2
    exit 1
fi

"$ADB" connect "$R1_IP" >/dev/null 2>&1 || true

echo "== pushing led_driver =="
"$ADB" -s "$R1_IP" push "$DRIVER" "$DEST/led_driver"
"$ADB" -s "$R1_IP" shell "chmod 755 $DEST/led_driver"

echo "== stopping any running instance =="
"$ADB" -s "$R1_IP" shell "su -c 'ps | grep \"[l]ed_driver\" | while read u p rest; do kill \$p 2>/dev/null; done'" >/dev/null 2>&1 || true
sleep 1

echo "== starting led_driver as root =="
# adb shell waits for the remote shell's stdout to close; the nohup'd daemon
# keeps it open, so bound the wait with a timeout. The daemon itself survives.
timeout 10 "$ADB" -s "$R1_IP" shell \
    "su -c 'cd $DEST && nohup ./led_driver >/data/local/tmp/xz/led_driver.log 2>&1 </dev/null &'" \
    >/dev/null 2>&1 || true

echo "== installing magisk boot script (auto-start on reboot) =="
"$ADB" -s "$R1_IP" shell "su -c 'mkdir -p /data/adb/service.d'"
"$ADB" -s "$R1_IP" shell "su -c 'echo -e \"#!/system/bin/sh\n[ -x /data/local/tmp/xz/led_driver ] || exit 0\nkill \\\$(pidof led_driver) 2>/dev/null\ncd /data/local/tmp/xz && nohup ./led_driver >/data/local/tmp/xz/led_driver.log 2>&1 &\" > /data/adb/service.d/led_driver.sh && chmod 755 /data/adb/service.d/led_driver.sh'"

sleep 2
echo "== verify =="
"$ADB" -s "$R1_IP" shell "ps | grep led_driver"
"$ADB" -s "$R1_IP" shell "cat /data/local/tmp/xz/led_driver.log"

echo "deploy done: $DEST/led_driver (port 17482, loopback)"
