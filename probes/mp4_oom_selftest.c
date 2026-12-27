/* Host self-test for stream_mp4.c allocation failures.
 *
 * Build with the allocator wrapped:
 *   cc -Istream probes/mp4_oom_selftest.c stream/stream_mp4.c \
 *      -Wl,--wrap=realloc -o /tmp/mp4_oom_selftest
 *
 * The test fails realloc at every possible call site and verifies that the
 * builders return an error instead of reading a NULL/short header. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "stream_mp4.h"

static int g_fail_at = 0;
static int g_calls = 0;

void *__real_realloc(void *p, size_t n);
void *__wrap_realloc(void *p, size_t n) {
    g_calls++;
    if (g_fail_at > 0 && g_calls >= g_fail_at) return NULL;
    return __real_realloc(p, n);
}

static int check_output(const uint8_t *p, size_t n, const char type[4]) {
    return p && n >= 8 && memcmp(p + 4, type, 4) == 0;
}

int main(void) {
    static const uint8_t sps[4] = {0x67, 0x64, 0x00, 0x1f};
    static const uint8_t pps[1] = {0x68};
    static const uint8_t annexb[] = {0x00, 0x00, 0x00, 0x01, 0x65, 0x88, 0x84, 0x21};
    int failures = 0;

    for (int fail_at = 1; fail_at <= 80; fail_at++) {
        g_fail_at = fail_at;
        g_calls = 0;
        uint8_t *out = NULL;
        size_t out_len = 0;
        int rc = stream_mp4_video_init(sps, sizeof(sps), pps, sizeof(pps),
                                       1280, 720, &out, &out_len);
        if (rc == 0) {
            if (!check_output(out, out_len, "ftyp")) {
                fprintf(stderr, "video_init fail_at=%d: bad output\n", fail_at);
                failures++;
            }
        } else if (out) {
            fprintf(stderr, "video_init fail_at=%d: returned data on error\n", fail_at);
            failures++;
        }
        free(out);

        g_calls = 0;
        uint8_t *frag = NULL;
        size_t frag_len = 0;
        rc = stream_mp4_video_fragment(annexb, sizeof(annexb), 0, 3000, 1, 1,
                                       &frag, &frag_len);
        if (rc == 0) {
            if (!check_output(frag, frag_len, "moof")) {
                fprintf(stderr, "video_fragment fail_at=%d: bad output\n", fail_at);
                failures++;
            }
        } else if (frag) {
            fprintf(stderr, "video_fragment fail_at=%d: returned data on error\n", fail_at);
            failures++;
        }
        free(frag);
    }

    if (failures) {
        fprintf(stderr, "%d MP4 OOM self-test(s) failed\n", failures);
        return 1;
    }
    puts("mp4 oom self-test ok");
    return 0;
}
