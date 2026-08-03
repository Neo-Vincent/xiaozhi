#!/usr/bin/env bash
# Download the sherpa-onnx KWS wake-word model for xiaozhi-cli.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
DEST="$ROOT/models"
mkdir -p "$DEST"

MODEL="sherpa-onnx-kws-zipformer-wenetspeech-3.3M-2024-01-01"
if [ -f "$DEST/$MODEL/encoder-epoch-12-avg-2-chunk-16-left-64.int8.onnx" ]; then
    echo "Model already present: $DEST/$MODEL"
    exit 0
fi

echo "Downloading $MODEL..."
curl -L -o /tmp/kws-model.tar.bz2 \
    "https://github.com/k2-fsa/sherpa-onnx/releases/download/kws-models/$MODEL.tar.bz2"
tar xjf /tmp/kws-model.tar.bz2 -C "$DEST"
echo "Model ready: $DEST/$MODEL"
