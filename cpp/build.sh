#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
OUT_DIR="${SCRIPT_DIR}/../public/wasm"
mkdir -p "${OUT_DIR}"

emcc -std=c++17 -O3 \
  -I"${SCRIPT_DIR}" \
  "${SCRIPT_DIR}/main.cpp" \
  "${SCRIPT_DIR}/image_ops.cpp" \
  "${SCRIPT_DIR}/passport.cpp" \
  "${SCRIPT_DIR}/compressor.cpp" \
  "${SCRIPT_DIR}/pdf_writer.cpp" \
  "${SCRIPT_DIR}/bg_remover.cpp" \
  -o "${OUT_DIR}/pictools.js" \
  --bind \
  -s MODULARIZE=1 \
  -s EXPORT_ES6=1 \
  -s ALLOW_MEMORY_GROWTH=1 \
  -s DEFAULT_TO_CXX=1 \
  -s EXPORTED_RUNTIME_METHODS='["HEAPU8"]'

echo "Built ${OUT_DIR}/pictools.js and ${OUT_DIR}/pictools.wasm"
