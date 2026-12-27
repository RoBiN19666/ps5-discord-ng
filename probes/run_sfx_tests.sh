#!/usr/bin/env bash
# Host test for the Discord cue player with a fake AudioOut backend.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
TMP="$(mktemp -d)"
trap 'rm -rf "$TMP"' EXIT

c++ -std=c++17 -O1 -g -fsanitize=address -fno-omit-frame-pointer \
    -I"$ROOT/stream" \
    "$ROOT/probes/sfx_selftest.cpp" \
    "$ROOT/stream/stream_sfx.cpp" \
    "$ROOT/probes/sfx_selftest_assets.S" \
    -lpthread -o "$TMP/sfx_selftest"
ASAN_OPTIONS=detect_leaks=0 "$TMP/sfx_selftest"
