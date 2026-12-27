#!/usr/bin/env bash
# Host ASan regression test for the Edge264 input/teardown integration.
# The optional DNG_EDGE264_FUZZ=1 mutation mode is diagnostic only: at the
# vendored commit, malformed slice data can make Edge264 hang.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
TMP="$(mktemp -d)"
trap 'rm -rf "$TMP"' EXIT
CC="${CC:-cc}"

"$CC" -O1 -g -std=gnu11 -flax-vector-conversions -march=x86-64-v2 \
    -DENODATA=87 -Wno-override-init -w \
    -fsanitize=address -fno-omit-frame-pointer \
    -I"$ROOT/third_party/edge264" \
    "$ROOT/probes/edge264_fuzz.c" "$ROOT/third_party/edge264/edge264.c" \
    -o "$TMP/edge264_fuzz" -lpthread

ASAN_OPTIONS=detect_leaks=0 "$TMP/edge264_fuzz" \
    "$ROOT/probes/edge264_sample.264" 1 0 2

if [ "${DNG_EDGE264_FUZZ:-0}" = "1" ]; then
    ASAN_OPTIONS=detect_leaks=0 "$TMP/edge264_fuzz" \
        "$ROOT/probes/edge264_sample.264" 100 2 2
fi
