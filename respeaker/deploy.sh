#!/usr/bin/env bash
# Build and deploy xiaozhi-cli to the Seeed ReSpeaker Core v2 (armv7, Debian 9).
#
#   ./deploy.sh              push sources + run the SDK setup + native build
#   ./deploy.sh --run        ... then run the engine in the foreground
#   ./deploy.sh --install    ... then install a systemd service (needs sudo)
#
# Env:
#   BOARD        ssh target                 (default neo@192.168.9.101)
#   REMOTE_DIR   source/build dir on board  (default /home/neo/xiaozhi-cli)
set -euo pipefail

BOARD="${BOARD:-neo@192.168.9.101}"
REMOTE_DIR="${REMOTE_DIR:-/home/neo/xiaozhi-cli}"
ROOT="$(cd "$(dirname "$0")/.." && pwd)"

DO_RUN=0
DO_INSTALL=0
for arg in "$@"; do
    case "$arg" in
        --run) DO_RUN=1 ;;
        --install) DO_INSTALL=1 ;;
        *) echo "unknown option: $arg" >&2; exit 1 ;;
    esac
done

echo "== pushing sources to $BOARD:$REMOTE_DIR =="
ssh "$BOARD" "mkdir -p '$REMOTE_DIR'"
tar -C "$ROOT" -czf - src third_party/cJSON third_party/minimp3 prompts \
    models/sherpa-onnx-kws-zipformer-wenetspeech-3.3M-2024-01-01 \
    models/silero_vad.onnx respeaker \
    | ssh "$BOARD" "tar -xzf - -C '$REMOTE_DIR'"
ssh "$BOARD" "chmod +x '$REMOTE_DIR'/respeaker/*.sh"

# The static keyword-spotter helper is cross-compiled on the host (the board
# glibc is too old for sherpa). Build it if the toolchain/sherpa are present,
# otherwise push the prebuilt one if it exists.
if [ -n "${XC:-}" ] && [ -n "${SHERPA_BUILD:-}" ]; then
    echo "== cross-building static kws_helper =="
    bash "$ROOT/respeaker/build_kws_helper.sh"
fi
if [ -x "$ROOT/build-respeaker/kws_helper" ]; then
    echo "== pushing kws_helper =="
    ssh "$BOARD" "mkdir -p '$REMOTE_DIR'"
    scp -q "$ROOT/build-respeaker/kws_helper" "$BOARD:$REMOTE_DIR/kws_helper"
else
    echo "WARNING: no build-respeaker/kws_helper; wake word will not work" >&2
    echo "         run: XC=... SHERPA_BUILD=... respeaker/build_kws_helper.sh" >&2
fi

echo "== ensuring SDK prerequisites =="
ssh "$BOARD" "'$REMOTE_DIR'/respeaker/setup_sdk.sh"

echo "== native build on board =="
ssh "$BOARD" "'$REMOTE_DIR'/respeaker/board_build.sh '$REMOTE_DIR'"

if [[ "$DO_INSTALL" == "1" ]]; then
    echo "== installing config + systemd service (sudo) =="
    ssh "$BOARD" "install -m644 '$REMOTE_DIR'/respeaker/config.json '$REMOTE_DIR'/config.json"
    # The service runs as the login user with RT privileges so librespeaker's
    # SCHED_FIFO setup succeeds (the binary's shim also tolerates EPERM).
    sed -e "s#@REMOTE_DIR@#$REMOTE_DIR#g" -e "s#@USER@#$(whoami)#g" \
        "$ROOT/respeaker/xiaozhi.service" \
        | ssh "$BOARD" "cat > /tmp/xiaozhi.service && sudo cp /tmp/xiaozhi.service /etc/systemd/system/xiaozhi.service && sudo systemctl daemon-reload && sudo systemctl enable --now xiaozhi"
fi

if [[ "$DO_RUN" == "1" ]]; then
    echo "== running (Ctrl-C to stop) =="
    ssh -t "$BOARD" "cd '$REMOTE_DIR' && ./respeaker/run.sh"
fi

echo "== deploy done =="