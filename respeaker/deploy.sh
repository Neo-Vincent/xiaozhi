#!/usr/bin/env bash
# Build and deploy xiaozhi-cli to the Seeed ReSpeaker Core v2 (armv7, Debian 9).
#
# The whole binary is CROSS-COMPILED on the host with the GCC 6.3 toolchain that
# matches the board (glibc 2.24 / libstdc++ 6.3); nothing is compiled on the
# board. Only the binary + model + prompts + config are pushed.
#
#   ./deploy.sh              cross-build + push + install files
#   ./deploy.sh --binary     push a prebuilt build-respeaker/xiaozhi_cli
#   ./deploy.sh --run        ... then run the engine in the foreground
#   ./deploy.sh --install    ... then install a systemd service (needs sudo)
#
# Env:
#   BOARD        ssh target                 (default neo@192.168.9.101)
#   REMOTE_DIR   deploy dir on board        (default /home/neo/xiaozhi-cli)
#   XC6          GCC 6.3 cross prefix       (default <repo>/toolchain/gcc6)
set -euo pipefail

BOARD="${BOARD:-neo@192.168.9.101}"
REMOTE_DIR="${REMOTE_DIR:-/home/neo/xiaozhi-cli}"
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
XC6="${XC6:-$ROOT/toolchain/gcc6}"

DO_RUN=0
DO_INSTALL=0
DO_BINARY=0
for arg in "$@"; do
    case "$arg" in
        --run) DO_RUN=1 ;;
        --install) DO_INSTALL=1 ;;
        --binary) DO_BINARY=1 ;;
        *) echo "unknown option: $arg" >&2; exit 1 ;;
    esac
done

BIN="$ROOT/build-respeaker/xiaozhi_cli"
if [ "$DO_BINARY" = "1" ]; then
    # Release-package path: the binary was cross-built on the maintainer's
    # machine and shipped in the zip, so no toolchain is needed here.
    echo "== using prebuilt xiaozhi_cli =="
    [ -x "$BIN" ] || { echo "ERROR: $BIN missing" >&2; exit 1; }
else
    # --- cross-build MNN KWS libs (once) -----------------------------------
    if [ "${SKIP_MNN:-0}" != "1" ] && [ -x "$XC6/usr/bin/arm-linux-gnueabihf-g++-6" ]; then
        echo "== cross-building MNN KWS static libs (GCC 6.3) =="
        XC6="$XC6" bash "$ROOT/respeaker/build_kws_mnn.sh"
    fi

    # --- cross-build the whole binary --------------------------------------
    echo "== cross-building xiaozhi_cli =="
    XC6="$XC6" bash "$ROOT/respeaker/build_respeaker.sh"
    [ -x "$BIN" ] || { echo "ERROR: $BIN missing" >&2; exit 1; }
fi

# --- ship binary + runtime assets ------------------------------------------
echo "== pushing to $BOARD:$REMOTE_DIR =="
ssh "$BOARD" "mkdir -p '$REMOTE_DIR' '$REMOTE_DIR/build-respeaker' '$REMOTE_DIR/prompts'"
scp -q "$BIN" "$BOARD:$REMOTE_DIR/build-respeaker/xiaozhi_cli"
tar -C "$ROOT" -czf - prompts models/kws-zipformer-wenetspeech-3.3M-MNN \
    models/silero_vad.mnn respeaker \
    | ssh "$BOARD" "tar -xzf - -C '$REMOTE_DIR'"
ssh "$BOARD" "chmod +x '$REMOTE_DIR'/respeaker/*.sh '$REMOTE_DIR'/build-respeaker/xiaozhi_cli"

if [[ "$DO_INSTALL" == "1" ]]; then
    echo "== installing config + systemd service on the board (root) =="
    # The board-side installer owns config placement, user detection and the
    # systemd unit; it is idempotent, so re-running just refreshes everything.
    ssh "$BOARD" "sudo bash '$REMOTE_DIR'/respeaker/install.sh"
fi

if [[ "$DO_RUN" == "1" ]]; then
    echo "== running (Ctrl-C to stop) =="
    ssh -t "$BOARD" "cd '$REMOTE_DIR' && ./respeaker/run.sh"
fi

echo "== deploy done =="