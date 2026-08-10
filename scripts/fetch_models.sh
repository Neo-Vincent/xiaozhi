#!/usr/bin/env bash
# Download the models used by xiaozhi-cli:
#   - sherpa-onnx KWS wake-word model (zipformer wenetspeech)
#   - silero_vad.onnx neural VAD model
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
DEST="$ROOT/models"
mkdir -p "$DEST"

MODEL="sherpa-onnx-kws-zipformer-zh-en-3M-2025-12-20"
if [ -f "$DEST/$MODEL/encoder-epoch-13-avg-2-chunk-16-left-64.int8.onnx" ]; then
    echo "KWS model already present: $DEST/$MODEL"
else
    echo "Downloading $MODEL..."
    curl -L -o /tmp/kws-model.tar.bz2 \
        "https://github.com/k2-fsa/sherpa-onnx/releases/download/kws-models/$MODEL.tar.bz2"
    tar xjf /tmp/kws-model.tar.bz2 -C "$DEST"
    rm -rf "$DEST/$MODEL/test_wavs"
    echo "KWS model ready: $DEST/$MODEL"
fi

if [ -f "$DEST/silero_vad.onnx" ]; then
    echo "Silero VAD model already present: $DEST/silero_vad.onnx"
else
    echo "Downloading silero_vad.onnx..."
    # v4.0 tag = the classic silero v4 model (input/sr/h/c) that runs on old
    # onnxruntime (the R1 uses 1.9.15). Newer v5 exports need ORT >= 1.17.
    curl -L -o "$DEST/silero_vad.onnx" \
        "https://github.com/snakers4/silero-vad/raw/v4.0/files/silero_vad.onnx"
    echo "Silero VAD model ready: $DEST/silero_vad.onnx"
fi

