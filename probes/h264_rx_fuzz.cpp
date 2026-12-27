/*
 * Host ASan fuzz test for the H.264 RTP depacketizer/access-unit assembler.
 * Feeds random RTP payloads, FU-A/STAP-A fragments, sequence/timestamp jumps
 * and oversized NALs.  Keeps the parser independent of the PS5 RTC stack.
 */
#include "stream_h264_rx.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <vector>

static uint32_t rng_state = 0x9e3779b9u;
static uint32_t rng_next(void) {
    uint32_t x = rng_state;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    rng_state = x;
    return x;
}

static int failures;
static void check(int ok, const char *what) {
    if (!ok) {
        std::fprintf(stderr, "h264 rx fuzz FAILED: %s\n", what);
        failures++;
    }
}

int main(int argc, char **argv) {
    int iterations = argc > 1 ? std::atoi(argv[1]) : 50000;
    if (iterations < 1) iterations = 1;
    VideoRx rx;
    std::vector<uint8_t> buf(4096);
    uint32_t seq = 0, ts = 0;
    int frames = 0;

    for (int it = 0; it < iterations; ++it) {
        uint32_t r = rng_next();
        size_t len = ((r & 0xffu) == 0) ? (1u + (rng_next() % 8192u))
                                        : (1u + (rng_next() % 1500u));
        if (len > buf.size()) buf.resize(len);
        for (size_t i = 0; i < len; ++i) buf[i] = (uint8_t)rng_next();

        uint32_t kind = rng_next() % 10u;
        if (kind < 6u) {
            static const uint8_t types[] = {1, 5, 7, 8, 24, 28};
            buf[0] = (uint8_t)((buf[0] & 0xe0u) | types[rng_next() % 6u]);
        }
        if (kind == 7u && len >= 2) {
            buf[0] = (uint8_t)((buf[0] & 0xe0u) | 28u);
            buf[1] = (uint8_t)(rng_next() & 0x3fu);
            if (rng_next() & 1u) buf[1] |= 0x80u;
            if (rng_next() & 1u) buf[1] |= 0x40u;
        }
        if (kind == 8u && len >= 2u) {
            buf[0] = (uint8_t)((buf[0] & 0xe0u) | 24u);
        }

        if ((rng_next() % 20u) == 0u) ts += 3000u;
        else if ((rng_next() % 3u) == 0u) ts += 80u;
        seq += 1u + ((rng_next() % 50u) == 0u ? (rng_next() % 7u) : 0u);
        if ((rng_next() % 5000u) == 0u) rx.reset_frame();

        int marker = (int)(rng_next() & 1u);
        const uint8_t *out = nullptr;
        size_t out_len = 0;
        uint32_t out_ts = 0;
        int out_idr = 0;
        int got = rx.feed(buf.data(), len, (uint16_t)seq, ts, marker,
                          out, out_len, out_ts, out_idr);
        if (got) {
            frames++;
            check(out != nullptr && out_len > 0 && out_len <= rx.kMaxAccessUnit,
                  "frame bounds");
        }
        check(rx.frame.size() <= rx.kMaxAccessUnit, "access-unit limit");
        check(rx.nalu.size() <= rx.kMaxNal, "NAL limit");
    }

    /* Targeted rejection paths. */
    std::vector<uint8_t> big(rx.kMaxNal + 1u, 0x5a);
    big[0] = 0x65;
    const uint8_t *out = nullptr;
    size_t out_len = 0;
    uint32_t out_ts = 0;
    int out_idr = 0;
    rx.reset_frame();
    check(rx.feed(big.data(), big.size(), 1, 1, 1, out, out_len, out_ts, out_idr) == 0,
          "oversized single NAL rejected");
    check(rx.need_keyframe != 0, "oversized NAL requests keyframe");

    uint8_t stap[8] = {0x78, 0x00, 0x02, 0x41, 0x42, 0xff, 0xff, 0x99};
    rx.reset_frame();
    rx.feed(stap, sizeof(stap), 2, 2, 1, out, out_len, out_ts, out_idr);
    check(rx.frame.size() <= rx.kMaxAccessUnit, "malformed STAP-A bounded");

    rx.reset_frame();
    if (failures) return 1;
    std::printf("h264 rx fuzz ok frames=%d\n", frames);
    return 0;
}
