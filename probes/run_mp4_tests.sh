#!/usr/bin/env bash
# Host tests for the fragmented-MP4 writer (no PS5 SDK or crypto needed).
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
TMP="$(mktemp -d)"
trap 'rm -rf "$TMP"' EXIT

cc -I"$ROOT/stream" "$ROOT/probes/mp4_oom_selftest.c" "$ROOT/stream/stream_mp4.c" \
   -Wl,--wrap=realloc -o "$TMP/mp4_oom_selftest"
"$TMP/mp4_oom_selftest"

cd "$TMP"
ffmpeg -loglevel error -y -f lavfi -i testsrc=size=320x240:rate=30 -t 2 \
       -c:v libx264 -x264-params aud=1 -pix_fmt yuv420p -f h264 video.h264
ffmpeg -loglevel error -y -f lavfi -i sine=frequency=440:sample_rate=48000 -t 2 \
       -c:a libopus -b:a 64k audio.ogg
python3 "$ROOT/probes/mp4_selftest_prepare.py"
cc -I"$ROOT/stream" "$ROOT/probes/mp4_selftest.c" "$ROOT/stream/stream_mp4.c" \
   -o "$TMP/mp4_selftest"
"$TMP/mp4_selftest"
ffprobe -v error -show_entries format=duration,format_name -of default=nw=1 video.mp4
ffprobe -v error -show_entries format=duration,format_name -of default=nw=1 audio.mp4
