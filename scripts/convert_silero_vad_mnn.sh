#!/usr/bin/env bash
# Convert the Silero VAD ONNX model to MNN for the in-process MNN VAD
# (src/vad_mnn). The MNN model keeps the Silero v4 graph (input/sr/h/c ->
# output/hn/cn) and is loaded at runtime via MNN::Express::Module.
#
# Requires the MNN Python package (pip install MNN); its native converter is
# invoked directly through `_tools` to avoid the wrapper's logging dependency.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
ONNX="${1:-$ROOT/models/silero_vad.onnx}"
MNN="${2:-$ROOT/models/silero_vad.mnn}"

if [ ! -f "$ONNX" ]; then
    echo "ONNX model not found: $ONNX" >&2
    echo "Run scripts/fetch_models.sh first." >&2
    exit 1
fi

if [ -f "$MNN" ] && [ "$MNN" -nt "$ONNX" ]; then
    echo "MNN VAD model already present: $MNN"
    exit 0
fi

echo "Converting $ONNX -> $MNN"
python3 - "$ONNX" "$MNN" <<'PY'
import sys

try:
    import _tools
except ImportError:
    sys.stderr.write(
        "MNN Python package not found; install it with: pip install MNN\n")
    sys.exit(1)

src, dst = sys.argv[1], sys.argv[2]
argv = ["mnnconvert", "-f", "ONNX",
        "--modelFile", src,
        "--MNNModel", dst,
        "--bizCode", "MNN",
        "--fp16", "0"]
_tools.mnnconvert(argv)
PY

echo "MNN VAD model ready: $MNN"
