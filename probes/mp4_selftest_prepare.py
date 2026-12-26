#!/usr/bin/env python3
"""Prepare Annex-B H.264 AUs and raw Opus packets for probes/mp4_selftest.c.

Inputs in the current directory:
  video.h264  (Annex-B H.264 with AUD NAL units, e.g. x264 aud=1)
  audio.ogg   (Ogg Opus)
Outputs:
  sps.bin pps.bin video_frames.bin audio_frames.bin
"""
import struct

data = open("video.h264", "rb").read()
nals = []
i = 0
while i + 3 < len(data):
    if data[i:i + 3] == b"\x00\x00\x01":
        sc = 3
    elif i + 4 < len(data) and data[i:i + 4] == b"\x00\x00\x00\x01":
        sc = 4
    else:
        i += 1
        continue
    start = i + sc
    j = start
    while j + 3 < len(data):
        if data[j:j + 3] == b"\x00\x00\x01" or (j + 4 < len(data) and data[j:j + 4] == b"\x00\x00\x00\x01"):
            break
        j += 1
    else:
        j = len(data)
    nals.append(data[start:j])
    i = j

sps = next(n for n in nals if (n[0] & 0x1f) == 7)
pps = next(n for n in nals if (n[0] & 0x1f) == 8)
open("sps.bin", "wb").write(sps)
open("pps.bin", "wb").write(pps)

frames = []
cur = []
for n in nals:
    t = n[0] & 0x1f
    if t == 9:
        if cur:
            frames.append(cur)
        cur = [n]
    else:
        cur.append(n)
if cur:
    frames.append(cur)

with open("video_frames.bin", "wb") as f:
    ts = 0
    for fr in frames:
        au = b"".join(b"\x00\x00\x00\x01" + x for x in fr)
        key = any((x[0] & 0x1f) == 5 for x in fr)
        f.write(struct.pack("<IIII", len(au), 1 if key else 0, ts, 3000))
        f.write(au)
        ts += 3000
print("video frames:", len(frames))

ogg = open("audio.ogg", "rb").read()
packets = []
cur = b""
pos = 0
while pos + 27 <= len(ogg):
    if ogg[pos:pos + 4] != b"OggS":
        break
    nseg = ogg[pos + 26]
    segs = ogg[pos + 27:pos + 27 + nseg]
    p = pos + 27 + nseg
    for s in segs:
        cur += ogg[p:p + s]
        p += s
        if s < 255:
            packets.append(cur)
            cur = b""
    pos = p

# OpusHead and OpusTags precede the audio packets.
audio = packets[2:]
with open("audio_frames.bin", "wb") as f:
    ts = 0
    for pkt in audio:
        f.write(struct.pack("<III", len(pkt), ts, 960))
        f.write(pkt)
        ts += 960
print("audio frames:", len(audio))
