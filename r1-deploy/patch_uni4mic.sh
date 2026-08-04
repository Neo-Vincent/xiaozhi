#!/usr/bin/env bash
# Patch the Phicomm R1 4-mic array HAL to stop the UNI_4MIC logcat flood.
#
# The stock libuni4michal.so in the R1 firmware is a DEBUG build that dumps
# raw 4-mic PCM to logcat at ~5,250 lines/sec, 24/7. This saturates logd
# (RSS 9MB -> 23MB; CPU ~24% whenever a reader drains it) and swamps any
# adb logcat debugging session. There is no runtime switch (no property /
# config file), so the only fix is a 2-byte binary patch: make
# uni_4mic_debug_print return immediately. The mic array DSP processing is
# untouched.
#
# Patch:  libuni4michal.so @ offset 0x3b4c (file .text)
#         0e b4  (push {r1,r2,r3})   ->   70 47  (bx lr)
#
# Usage:
#   ADB=/path/to/adb R1_IP=192.168.9.237:5555 ./patch_uni4mic.sh [--no-verify]
#
# Always backs up the live device lib first. Undo with restore-uni4mic.sh.
set -euo pipefail

ADB="${ADB:-adb}"
R1_IP="${R1_IP:-192.168.9.237:5555}"
DEST=/data/local/tmp/xz
HERE="$(cd "$(dirname "$0")" && pwd)"
STOCK="$HERE/libuni4michal.so.stock"
PAT="$HERE/libuni4michal.so.patched"
PATCH_OFFSET_HEX=0x3b4c
ORIG_BYTES="0eb4"   # push {r1,r2,r3}
NEW_BYTES="7047"    # bx lr
VERIFY=1
[ "${1:-}" = "--no-verify" ] && VERIFY=0

connect() { "$ADB" -s "$R1_IP" "$@"; }

"$ADB" connect "$R1_IP" >/dev/null 2>&1 || true

echo "== sanity-check stock lib =="
if [ ! -f "$STOCK" ]; then
    echo "ERROR: missing $STOCK" >&2
    exit 1
fi
if [ "$(xxd -p -s $PATCH_OFFSET_HEX -l 2 "$STOCK")" != "$ORIG_BYTES" ]; then
    echo "ERROR: expected '$ORIG_BYTES' at offset $PATCH_OFFSET_HEX, got " \
         "'$(xxd -p -s $PATCH_OFFSET_HEX -l 2 "$STOCK")'; refusing to patch" >&2
    exit 1
fi

echo "== build patched lib =="
cp "$STOCK" "$PAT"
printf '\x70\x47' | dd of="$PAT" bs=1 seek=$((PATCH_OFFSET_HEX)) conv=notrunc status=none
if [ "$(xxd -p -s $PATCH_OFFSET_HEX -l 2 "$PAT")" != "$NEW_BYTES" ]; then
    echo "ERROR: patch did not apply" >&2
    exit 1
fi
echo "patched: $PAT ($(sha1sum "$PAT" | cut -d' ' -f1))"

echo "== device backup =="
connect shell "su -c 'mkdir -p $DEST'"
connect shell "su -c 'test -f $DEST/libuni4michal.so.orig || cp /system/lib/libuni4michal.so $DEST/libuni4michal.so.orig'"
connect push "$PAT" "$DEST/libuni4michal.so.patched" >/dev/null

echo "== deploy (remount rw -> install -> remount ro) =="
connect shell "su -c 'mount -o rw,remount /system'"
connect shell "su -c 'cp $DEST/libuni4michal.so.patched /system/lib/libuni4michal.so && chmod 644 /system/lib/libuni4michal.so && chown root:root /system/lib/libuni4michal.so && sync'"
connect shell "su -c 'mount -o ro,remount /system'"

echo "== restart mediaserver =="
connect shell "su -c 'setprop ctl.restart media'"
sleep 6

if [ "$VERIFY" = "1" ]; then
    echo "== verify =="
    N="$(connect shell 'logcat -d -s UNI_4MIC -t 1000' 2>/dev/null | grep -c UNI_4MIC || true)"
    echo "UNI_4MIC lines in tail-1000: $N"
    connect shell 'logcat -d -t 1000' 2>/dev/null | grep -q 'uni_4mic_pcm_open success' \
        && echo "mic array pcm open: OK" || echo "mic array pcm open: NOT SEEN (check mediaserver)"
fi

echo "done. The change persists across reboots; see README.md for rollback."
