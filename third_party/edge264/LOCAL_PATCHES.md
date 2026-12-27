# Local patches

Base: `db888b813b53949164d1548ce4ea676f48812a45` (2025-11-20), see
`SOURCE_COMMIT.txt`.

The PS5 caller pads H.264 access units and NAL buffers by 16 bytes on each side
in `stream/stream_native.cpp`, because Edge264's start-code scanner uses
16-byte vector loads.

The following small backports keep worker threads from racing decoder teardown
(the newer upstream cooperative-shutdown design is used here):

- `edge264.c`: replace `pthread_cancel` with a `quit` flag, a task-ready
  broadcast, and `pthread_join` in both `edge264_free` and the thread-creation
  failure path.
- `edge264.c`: allocate `Edge264Decoder` with `aligned_alloc(64, ...)` and
  zero it, instead of `calloc`. The structure contains 64-byte SIMD-aligned
  members; a plain `calloc` only guarantees 16-byte alignment and produced a
  `SIGBUS` on the PS5 at the second decoder allocation. A static assertion
  keeps the allocation size a multiple of 64.
- `edge264_headers.c`: workers wake on `quit` and exit before touching the
  decoder again.
- `edge264_internal.h`: add the `quit` field to `Edge264Decoder`.

`probes/edge264_fuzz.c` runs an ASan valid-sample regression test in CI. Its
optional mutation mode is diagnostic; at this vendored commit, malformed slice
payloads can still reach robustness faults inside Edge264, so that mode is not
part of CI.
