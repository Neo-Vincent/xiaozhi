#!/usr/bin/env bash
# Board-side installer for xiaozhi-cli (Seeed ReSpeaker Core v2, Debian 9).
#
# Runs ON the board as root. It expects the deploy tree (binary + models +
# prompts + respeaker/) to already be in place, i.e. after the host has run
# `respeaker/deploy.sh`. It then:
#   1. drops config.json into the deploy root (never overwrites an existing one),
#   2. renders + installs the systemd unit, pointing at the deploy root and
#      running as a normal user so librespeaker can reach that user's
#      PulseAudio,
#   3. enables and (re)starts the service.
#
# Usage (on the board):
#   sudo bash /home/neo/xiaozhi-cli/respeaker/install.sh
#   sudo bash /home/neo/xiaozhi-cli/respeaker/install.sh --user neo
#   sudo bash /home/neo/xiaozhi-cli/respeaker/install.sh --no-start
#   sudo bash /home/neo/xiaozhi-cli/respeaker/install.sh --uninstall
#
# Env:
#   USER_RUN   service user        (default: owner of the deploy root)
#   HTTP_PORT  status/config page  (default 8080)
set -euo pipefail

SELF_DIR="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$SELF_DIR/.." && pwd)"

BIN="$ROOT/build-respeaker/xiaozhi_cli"
SVC_NAME=xiaozhi
UNIT=/etc/systemd/system/$SVC_NAME.service

SVC_USER="${USER_RUN:-}"
DO_START=1
DO_UNINSTALL=0

usage() { sed -n '2,21p' "$0" | sed 's/^# \{0,1\}//'; exit "${1:-0}"; }

while [[ $# -gt 0 ]]; do
    case "$1" in
        --user) SVC_USER="${2:?--user needs a value}"; shift 2 ;;
        --no-start) DO_START=0; shift ;;
        --uninstall) DO_UNINSTALL=1; shift ;;
        -h|--help) usage 0 ;;
        *) echo "unknown option: $1" >&2; usage 1 ;;
    esac
done

if [[ "$(id -u)" -ne 0 ]]; then
    echo "ERROR: must be run as root (try: sudo bash $0)" >&2
    exit 1
fi

if [[ "$DO_UNINSTALL" == "1" ]]; then
    echo "== uninstalling $SVC_NAME service =="
    systemctl disable --now "$SVC_NAME" 2>/dev/null || true
    rm -f "$UNIT"
    systemctl daemon-reload
    echo "== removed $UNIT (deploy tree left untouched) =="
    exit 0
fi

# --- pick the service user -------------------------------------------------
if [[ -z "$SVC_USER" ]]; then
    SVC_USER="$(stat -c %U "$ROOT")"
fi
if ! id "$SVC_USER" >/dev/null 2>&1; then
    echo "ERROR: user '$SVC_USER' does not exist" >&2
    exit 1
fi
SVC_UID="$(id -u "$SVC_USER")"
SVC_GROUP="$(id -gn "$SVC_USER")"
SVC_XDG_DIR="${XZ_XDG_RUNTIME_DIR:-/run/user/$SVC_UID}"

# --- sanity-check the deploy tree ------------------------------------------
[[ -x "$BIN" ]] || { echo "ERROR: missing binary $BIN (run respeaker/deploy.sh on the host first)" >&2; exit 1; }
for f in "$ROOT/models/silero_vad.mnn" "$ROOT/models/kws-zipformer-wenetspeech-3.3M-MNN"; do
    [[ -e "$f" ]] || { echo "ERROR: missing $f (run respeaker/deploy.sh on the host first)" >&2; exit 1; }
done
[[ -f "$ROOT/respeaker/xiaozhi.service" ]] || { echo "ERROR: missing unit template" >&2; exit 1; }

echo "== installing xiaozhi =="
echo "   root      : $ROOT"
echo "   binary    : $BIN"
echo "   user      : $SVC_USER (uid $SVC_UID, group $SVC_GROUP)"
echo "   xdg dir   : $SVC_XDG_DIR"
echo "   http port : ${HTTP_PORT:-8080}"

# --- config ----------------------------------------------------------------
if [[ ! -f "$ROOT/config.json" ]]; then
    echo "== writing default config.json (edit it, or use http://<board>:${HTTP_PORT:-8080}/) =="
    install -m644 -o "$SVC_USER" -g "$SVC_GROUP" "$ROOT/respeaker/config.json" "$ROOT/config.json"
else
    echo "== keeping existing config.json =="
fi

# --- permissions -----------------------------------------------------------
chmod +x "$BIN" "$ROOT"/respeaker/*.sh 2>/dev/null || true
chown "$SVC_USER:$SVC_GROUP" "$ROOT/config.json" 2>/dev/null || true
# run.sh appends to this log; make sure it exists and is writable.
: > "$ROOT/xiaozhi.log" 2>/dev/null || true
chown "$SVC_USER:$SVC_GROUP" "$ROOT/xiaozhi.log" 2>/dev/null || true

# --- PulseAudio socket sanity ---------------------------------------------
if [[ ! -d "$SVC_XDG_DIR" ]]; then
    echo "WARN: $SVC_XDG_DIR not present; ensure $SVC_USER has a running"
    echo "      PulseAudio session at boot, or the mic/playback will fail."
fi

# --- systemd unit ----------------------------------------------------------
echo "== installing $UNIT =="
sed -e "s|@REMOTE_DIR@|$ROOT|g" \
    -e "s|@USER@|$SVC_USER|g" \
    -e "s|@GROUP@|$SVC_GROUP|g" \
    -e "s|@XDG_RUNTIME_DIR@|$SVC_XDG_DIR|g" \
    "$ROOT/respeaker/xiaozhi.service" > "$UNIT"
chmod 644 "$UNIT"

systemctl daemon-reload
systemctl enable "$SVC_NAME"

if [[ "$DO_START" == "1" ]]; then
    echo "== (re)starting $SVC_NAME =="
    systemctl restart "$SVC_NAME"
    sleep 1
    systemctl --no-pager --full status "$SVC_NAME" || true
else
    echo "== skipping start (--no-start); enable with: systemctl start $SVC_NAME =="
fi

echo "== install done =="
echo "   status page : http://<board>:${HTTP_PORT:-8080}/"
echo "   logs        : journalctl -u $SVC_NAME -f   (or $ROOT/xiaozhi.log)"
