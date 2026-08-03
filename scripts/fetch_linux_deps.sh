#!/usr/bin/env bash
# Fetch Linux build dependencies into third_party/.
#  - libopus static lib + headers (from a downloaded .deb or system)
#  - sherpa-onnx x86_64 shared lib
# Usage: scripts/fetch_linux_deps.sh
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
mkdir -p "$ROOT/third_party"

# --- libopus -------------------------------------------------------------
if [ ! -f "$ROOT/third_party/local-prefix/lib/libopus.a" ]; then
    echo "Downloading libopus (dev package)..."
    cd "$ROOT/third_party"
    rm -rf /tmp/xzcli-deb && mkdir -p /tmp/xzcli-deb && cd /tmp/xzcli-deb
    apt-get download libopus-dev 2>/dev/null || true
    if ls *.deb >/dev/null 2>&1; then
        for f in *.deb; do dpkg-deb -x "$f" .; done
        mkdir -p "$ROOT/third_party/local-prefix"
        cp -r usr/include/opus "$ROOT/third_party/local-prefix/include/"
        cp usr/lib/*/libopus.a "$ROOT/third_party/local-prefix/lib/"
    else
        echo "apt-get download failed; install libopus-dev manually:"
        echo "  sudo apt install libopus-dev"
        exit 1
    fi
fi

# --- sherpa-onnx x86_64 --------------------------------------------------
if [ ! -f "$ROOT/third_party/sherpa-prefix/lib/libsherpa-onnx-c-api.so" ]; then
    echo "Downloading sherpa-onnx v1.13.4 linux-x64 shared lib..."
    cd "$ROOT/third_party"
    curl -L -o sherpa-x64.tar.bz2 \
        "https://github.com/k2-fsa/sherpa-onnx/releases/download/v1.13.4/sherpa-onnx-v1.13.4-linux-x64-shared-lib.tar.bz2"
    rm -rf sherpa-x64 && mkdir -p sherpa-x64
    tar xjf sherpa-x64.tar.bz2 -C sherpa-x64 --strip-components=1
    mkdir -p sherpa-prefix/lib
    cp -r sherpa-x64/lib/*.so sherpa-prefix/lib/
    rm -rf sherpa-x64 sherpa-x64.tar.bz2
fi

echo "Linux deps ready."
