#!/usr/bin/env bash
# Run the ReSpeaker xiaozhi engine in the foreground.
#   CFG=<path>        JSON config                     (default ../config.json)
#   HTTP_PORT=<port>  web config/status server        (default 8080)
#   KWS_MODEL=<dir>   sherpa KWS model dir            (default bundled 2025 zh-en)
set -euo pipefail
DIR="$(cd "$(dirname "$0")/.." && pwd)"
BIN="$DIR/build-respeaker/xiaozhi_cli"
CFG="${CFG:-$DIR/respeaker/config.json}"
HTTP_PORT="${HTTP_PORT:-8080}"
KWS_MODEL="${KWS_MODEL:-$DIR/models/sherpa-onnx-kws-zipformer-wenetspeech-3.3M-2024-01-01}"

if [[ ! -x "$BIN" ]]; then
    echo "binary not built: $BIN (run respeaker/board_build.sh)" >&2
    exit 1
fi

# Cap the on-disk log at 10 MB (the board root is only ~3.4 GB). A watchdog
# trims the file to its last ~2 MB whenever it grows past 10 MB; it exits when
# the engine is gone. Writes must be O_APPEND for truncation to reclaim space.
LOG="${LOG:-$DIR/xiaozhi.log}"
: >> "$LOG"
exec >> "$LOG" 2>&1
(
    while pgrep -x xiaozhi_cli >/dev/null 2>&1; do
        sleep 5
        sz=$(stat -c %s "$LOG" 2>/dev/null || echo 0)
        if [ "$sz" -gt 10485760 ]; then
            if tail -c 2097152 "$LOG" > "$LOG.tmp" 2>/dev/null; then
                cat "$LOG.tmp" > "$LOG"
            fi
            rm -f "$LOG.tmp"
        fi
    done
) &

# librespeaker requires a running PulseAudio (it captures via PulseCollectorNode
# and playback goes through ALSA's pulse plugin). Make sure XDG_RUNTIME_DIR
# points at the session's PulseAudio socket.
export XDG_RUNTIME_DIR="${XDG_RUNTIME_DIR:-/run/user/$(id -u)}"

# The keyword spotter runs in the fully-static kws_helper process (the board's
# glibc is too old for the sherpa shared libs).
export XZ_KWS_HELPER="${XZ_KWS_HELPER:-$DIR/kws_helper}"
# Silero VAD model: the kws_helper only decodes while speech is present.
export XZ_VAD_MODEL="${XZ_VAD_MODEL:-$DIR/models/silero_vad.onnx}"

exec "$BIN" --config "$CFG" --http-port "$HTTP_PORT" --log-level 2 \
    -m "$KWS_MODEL" -w "你好小智"