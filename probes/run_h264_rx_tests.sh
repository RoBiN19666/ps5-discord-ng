#!/usr/bin/env bash
# Host ASan fuzz test for the H.264 RTP depacketizer.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
TMP="$(mktemp -d)"
trap 'rm -rf "$TMP"' EXIT

c++ -std=c++17 -O1 -g -fsanitize=address -fno-omit-frame-pointer \
    -I"$ROOT/stream" "$ROOT/probes/h264_rx_fuzz.cpp" \
    -o "$TMP/h264_rx_fuzz"
ASAN_OPTIONS=detect_leaks=0 "$TMP/h264_rx_fuzz" "${1:-50000}"
