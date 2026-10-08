#!/usr/bin/env bash
# Download the models used by xiaozhi-cli:
#   - MNN KWS wake-word model (zipformer wenetspeech, encoder/decoder/joiner)
#   - silero_vad.onnx neural VAD model (converted to silero_vad.mnn for MNN)
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
DEST="$ROOT/models"
mkdir -p "$DEST"

# MNN KWS model: the MNN conversion of sherpa-onnx's
# kws-zipformer-wenetspeech-3.3M-2024-01-01.
MODEL_DIR="$DEST/kws-zipformer-wenetspeech-3.3M-MNN"
HF_ENDPOINT="${HF_ENDPOINT:-https://huggingface.co}"
BASE="$HF_ENDPOINT/Jeryuk/kws-zipformer-wenetspeech-3.3M-MNN/resolve/main/kws-zipformer-wenetspeech-3.3M-MNN"
if [ -f "$MODEL_DIR/encoder-epoch-12-avg-2-chunk-16-left-64.mnn" ]; then
    echo "MNN KWS model already present: $MODEL_DIR"
else
    echo "Downloading MNN KWS model to $MODEL_DIR..."
    mkdir -p "$MODEL_DIR"
    for f in \
        encoder-epoch-12-avg-2-chunk-16-left-64.mnn \
        decoder-epoch-12-avg-2-chunk-16-left-64.mnn \
        joiner-epoch-12-avg-2-chunk-16-left-64.mnn \
        tokens.txt; do
        if [ -s "$MODEL_DIR/$f" ]; then
            echo "  skip $f (exists)"
            continue
        fi
        echo "  download $f"
        curl -fL --retry 3 -o "$MODEL_DIR/$f" "$BASE/$f?download=true"
    done
    echo "MNN KWS model ready: $MODEL_DIR"
fi

if [ -f "$DEST/silero_vad.onnx" ]; then
    echo "Silero VAD model already present: $DEST/silero_vad.onnx"
else
    echo "Downloading silero_vad.onnx..."
    # v4.0 tag = the classic silero v4 model (input/sr/h/c) that the MNN VAD
    # port loads. Newer v5 exports use a different I/O layout.
    curl -L -o "$DEST/silero_vad.onnx" \
        "https://github.com/snakers4/silero-vad/raw/v4.0/files/silero_vad.onnx"
    echo "Silero VAD model ready: $DEST/silero_vad.onnx"
fi

# Convert to MNN for the in-process MNN VAD (src/vad_mnn).
bash "$(dirname "$0")/convert_silero_vad_mnn.sh" \
    "$DEST/silero_vad.onnx" "$DEST/silero_vad.mnn"