#!/usr/bin/env bash
set -euo pipefail

# Build patched scrcpy-tdc Linux client binary from pinned upstream scrcpy source.
UPSTREAM="${1:?Usage: build-scrcpy-tdc.sh <scrcpy-src> <out-dir> [prebuilt-server]}"
OUT_DIR="${2:?Missing output directory}"
PREBUILT_SERVER="${3:-}"

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"
SRC_WORK="$OUT_DIR/src"
MESON_WORK="$OUT_DIR/meson-build"

mkdir -p "$OUT_DIR"
python3 "$REPO_ROOT/scrcpy-adapter/prepare-scrcpy-tdc.py" \
    --upstream "$UPSTREAM" \
    --out "$SRC_WORK"

rm -rf "$MESON_WORK"
MESON_ARGS=(
    setup "$MESON_WORK" "$SRC_WORK"
    --buildtype=release
    -Dcompile_app=true
    -Dcompile_server=false
    -Dv4l2=false
    -Dvaapi=false
)
if [[ -n "$PREBUILT_SERVER" ]]; then
    MESON_ARGS+=("-Dprebuilt_server=$(realpath "$PREBUILT_SERVER")")
fi

meson "${MESON_ARGS[@]}"
ninja -C "$MESON_WORK"

cp "$MESON_WORK/app/scrcpy" "$OUT_DIR/scrcpy-tdc"
chmod 0755 "$OUT_DIR/scrcpy-tdc"
if [[ -n "$PREBUILT_SERVER" && -f "$PREBUILT_SERVER" ]]; then
    cp "$PREBUILT_SERVER" "$OUT_DIR/scrcpy-server-tdc"
fi

echo "Built scrcpy-tdc: $OUT_DIR/scrcpy-tdc"
