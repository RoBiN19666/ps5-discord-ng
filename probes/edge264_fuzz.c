/*
 * Host mutation/ASan stress test for the bundled Edge264 decoder input path.
 *
 * The PS5 payload passes H.264 NAL units to Edge264 from an untrusted stream.
 * Edge264's start-code scanner uses 16-byte vector loads, so both the AU and
 * each NAL buffer need 16 bytes of padding on each side.  This test mirrors
 * that path and verifies there is no out-of-bounds access.  The default is a
 * valid-sample regression test; a nonzero flip count enables mutation mode.
 * Mutation mode currently reproduces known robustness faults inside Edge264
 * at the vendored commit (malformed slice data can deadlock a flush), so the
 * CI run keeps flips=0.  Build with -fsanitize=address.
 */
#include "edge264.h"

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PAD 16u

static uint32_t rng_state = 0x6d5a56b0u;
static int verbose;
static uint32_t rng_next(void) {
    uint32_t x = rng_state;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    rng_state = x;
    return x;
}

static uint8_t *read_file(const char *path, size_t *out_len) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return NULL; }
    long sz = ftell(f);
    if (sz <= 0 || sz > 2 * 1024 * 1024) { fclose(f); return NULL; }
    if (fseek(f, 0, SEEK_SET) != 0) { fclose(f); return NULL; }
    uint8_t *buf = (uint8_t *)malloc((size_t)sz);
    if (!buf) { fclose(f); return NULL; }
    if (fread(buf, 1, (size_t)sz, f) != (size_t)sz) {
        free(buf);
        fclose(f);
        return NULL;
    }
    fclose(f);
    *out_len = (size_t)sz;
    return buf;
}

static void free_nal(int ret, void *arg) {
    (void)ret;
    free(arg);
}

static int decode_buffer(Edge264Decoder *dec, const uint8_t *payload, size_t len) {
    const uint8_t *end = payload + len;
    const uint8_t *sc = edge264_find_start_code(payload, end, 0);
    while (sc < end) {
        const uint8_t *nal = sc + 3 + (sc[2] == 0);
        if (nal >= end) break;
        const uint8_t *next = edge264_find_start_code(nal, end, 0);
        if (next <= nal) break;
        size_t nal_len = (size_t)(next - nal);
        if (verbose) {
            fprintf(stderr, "  NAL type=%u len=%zu\n", nal[0] & 0x1f, nal_len);
            fflush(stderr);
        }
        uint8_t *base = (uint8_t *)calloc(1, PAD + nal_len + 4 + PAD);
        if (!base) return -1;
        uint8_t *nb = base + PAD;
        memcpy(nb, nal, nal_len);
        static const uint8_t sc4[4] = {0, 0, 0, 1};
        memcpy(nb + nal_len, sc4, 4);
        int res = 0;
        int tries = 0;
        for (;;) {
            res = edge264_decode_NAL(dec, nb, nb + nal_len + 4, 0,
                                     free_nal, base, NULL);
            if (res != ENOBUFS) break;
            Edge264Frame fr;
            while (edge264_get_frame(dec, &fr, 0) == 0) { }
            if (++tries > 64) break;
        }
        Edge264Frame fr;
        while (edge264_get_frame(dec, &fr, 0) == 0) { }
        /* Edge264 owns and frees the NAL buffer for 0/ENOTSUP/EBADMSG. */
        if (res == ENOBUFS || (res != 0 && res != ENOTSUP && res != EBADMSG))
            free(base);
        sc = next;
    }
    if (verbose) { fprintf(stderr, "  flush\n"); fflush(stderr); }
    edge264_flush(dec);
    if (verbose) { fprintf(stderr, "  flush done\n"); fflush(stderr); }
    Edge264Frame fr;
    while (edge264_get_frame(dec, &fr, 0) == 0) { }
    return 0;
}

int main(int argc, char **argv) {
    if (argc < 2) {
        fprintf(stderr, "usage: %s sample.264 [iterations] [flips] [threads]\n", argv[0]);
        return 2;
    }
    size_t sample_len = 0;
    uint8_t *sample = read_file(argv[1], &sample_len);
    if (!sample) {
        fprintf(stderr, "cannot read %s\n", argv[1]);
        return 2;
    }
    int iterations = argc > 2 ? atoi(argv[2]) : 1;
    int fixed_flips = argc > 3 ? atoi(argv[3]) : 0;
    int threads = argc > 4 ? atoi(argv[4]) : 2;
    verbose = getenv("EDGE264_FUZZ_VERBOSE") != NULL;
    if (iterations < 1) iterations = 1;

    /* Mutate only the payload of slice/SEI NALs.  Start codes, NAL headers,
     * SPS and PPS stay valid, so the test exercises the slice parser rather
     * than random unsupported stream headers. */
    struct mut_range { size_t off, len; } ranges[64];
    int nranges = 0;
    uint8_t *scanbuf = (uint8_t *)calloc(1, sample_len + 2 * PAD);
    if (scanbuf) {
        memcpy(scanbuf + PAD, sample, sample_len);
        const uint8_t *sp = scanbuf + PAD;
        const uint8_t *se = sp + sample_len;
        const uint8_t *sc = edge264_find_start_code(sp, se, 0);
        while (sc < se && nranges < 64) {
            const uint8_t *nal = sc + 3 + (sc[2] == 0);
            if (nal >= se) break;
            const uint8_t *next = edge264_find_start_code(nal, se, 0);
            if (next <= nal) break;
            unsigned type = nal[0] & 0x1f;
            size_t len = (size_t)(next - nal);
            if ((type == 1 || type == 5 || type == 6) && len > 1) {
                ranges[nranges].off = (size_t)(nal - sp) + 1;
                ranges[nranges].len = len - 1;
                nranges++;
            }
            sc = next;
        }
        free(scanbuf);
    }
    if (nranges == 0) {
        fprintf(stderr, "no mutable slice NALs found in %s\n", argv[1]);
        free(sample);
        return 2;
    }

    for (int it = 0; it < iterations; ++it) {
        if (verbose) { fprintf(stderr, "iter %d\n", it); fflush(stderr); }
        uint8_t *mutated = (uint8_t *)malloc(sample_len);
        uint8_t *padded = (uint8_t *)calloc(1, sample_len + 2 * PAD);
        if (!mutated || !padded) {
            free(mutated);
            free(padded);
            free(sample);
            return 2;
        }
        memcpy(mutated, sample, sample_len);
        int flips = fixed_flips >= 0 ? fixed_flips : 1 + (int)(rng_next() % 24u);
        for (int k = 0; k < flips; ++k) {
            const struct mut_range *r = &ranges[rng_next() % (uint32_t)nranges];
            size_t pos = r->off + (size_t)(rng_next() % (uint32_t)r->len);
            mutated[pos] ^= (uint8_t)(1u << (rng_next() & 7u));
        }
        memcpy(padded + PAD, mutated, sample_len);
        free(mutated);

        Edge264Decoder *dec = edge264_alloc(threads, NULL, NULL, 0, NULL, NULL, NULL);
        if (!dec) {
            free(padded);
            free(sample);
            return 2;
        }
        if (((uintptr_t)dec & 63u) != 0) {
            fprintf(stderr, "edge264 decoder pointer is not 64-byte aligned\n");
            edge264_free(&dec);
            free(padded);
            free(sample);
            return 2;
        }
        int rc = decode_buffer(dec, padded + PAD, sample_len);
        if (verbose) { fprintf(stderr, "  free decoder\n"); fflush(stderr); }
        edge264_free(&dec);
        if (verbose) { fprintf(stderr, "  freed\n"); fflush(stderr); }
        free(padded);
        if (rc != 0) {
            free(sample);
            return 2;
        }
    }
    free(sample);
    puts("edge264 fuzz ok");
    return 0;
}
