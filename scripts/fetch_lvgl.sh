#!/usr/bin/env bash
set -euo pipefail
ROOT_DIR="$(cd "$(dirname "$0")/.." && pwd)"
LVGL_DIR="$ROOT_DIR/third_party/lvgl"
LVGL_TAG="v9.2.2"

if [ -f "$LVGL_DIR/lvgl.h" ]; then
  echo "LVGL already present at $LVGL_DIR"
  exit 0
fi

mkdir -p "$ROOT_DIR/third_party"
git clone --depth 1 --filter=blob:none --sparse --branch "$LVGL_TAG" https://github.com/lvgl/lvgl.git "$LVGL_DIR"
git -C "$LVGL_DIR" sparse-checkout set src
echo "Fetched LVGL $LVGL_TAG successfully."
