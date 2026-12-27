#include "stream_pip.h"
#include "stream_log.h"

#include <openssl/evp.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define PIP_MAX_BYTES (512u * 1024u)
#define PIP_FRESH_MS  3000ULL

static pthread_mutex_t g_mtx = PTHREAD_MUTEX_INITIALIZER;
static uint8_t *g_jpeg;
static size_t g_len;
static int g_width, g_height;
static uint32_t g_seq;
static uint64_t g_ts;
static int g_native;

static uint64_t now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)(ts.tv_nsec / 1000000ULL);
}

/* The PiP producer is an Image decoder in ShellUI. Do not hand it an
 * arbitrarily huge JPEG just because it is under the byte limit. */
static int jpeg_dimensions_ok(const uint8_t *p, size_t len, int *out_w, int *out_h) {
    size_t i = 2;
    while (i + 4 <= len) {
        if (p[i] != 0xff) { i++; continue; }
        while (i < len && p[i] == 0xff) i++;
        if (i >= len) break;
        uint8_t m = p[i++];
        if (m == 0xd8 || m == 0xd9 || m == 0x01 || (m >= 0xd0 && m <= 0xd7)) continue;
        if (m == 0xda) break; /* SOS: no SOF before the scan */
        if (i + 2 > len) break;
        size_t seg = ((size_t)p[i] << 8) | p[i + 1];
        if (seg < 2 || i + seg > len) break;
        int is_sof = (m == 0xc0 || m == 0xc1 || m == 0xc2 || m == 0xc3 ||
                      m == 0xc5 || m == 0xc6 || m == 0xc7 || m == 0xc9 ||
                      m == 0xca || m == 0xcb || m == 0xcd || m == 0xce ||
                      m == 0xcf);
        if (is_sof) {
            if (seg < 7) return 0;
            unsigned h = ((unsigned)p[i + 3] << 8) | p[i + 4];
            unsigned w = ((unsigned)p[i + 5] << 8) | p[i + 6];
            if (w == 0 || h == 0 || w > 4096 || h > 4096 ||
                (uint64_t)w * h > 16u * 1024u * 1024u)
                return 0;
            if (out_w) *out_w = (int)w;
            if (out_h) *out_h = (int)h;
            return 1;
        }
        i += seg;
    }
    return 0;
}

int stream_pip_upload(const uint8_t *jpeg, size_t len) {
    if (!jpeg || len < 4 || len > PIP_MAX_BYTES) return -1;
    if (jpeg[0] != 0xff || jpeg[1] != 0xd8) return -1;
    if (jpeg[len - 2] != 0xff || jpeg[len - 1] != 0xd9) return -1;
    int jw = 0, jh = 0;
    if (!jpeg_dimensions_ok(jpeg, len, &jw, &jh)) return -1;
    uint8_t *copy = (uint8_t *)malloc(len);
    if (!copy) return -1;
    memcpy(copy, jpeg, len);

    pthread_mutex_lock(&g_mtx);
    int was_fresh = (g_len > 0 && now_ms() - g_ts < PIP_FRESH_MS);
    if (g_native && was_fresh) {
        pthread_mutex_unlock(&g_mtx);
        free(copy);
        return -1;
    }
    if (g_native) g_native = 0; /* native source went stale: browser may take over */
    free(g_jpeg);
    g_jpeg = copy;
    g_len = len;
    g_width = jw;
    g_height = jh;
    g_ts = now_ms();
    g_seq++;
    uint32_t seq = g_seq;
    pthread_mutex_unlock(&g_mtx);

    if (!was_fresh) slog("[pip] receiving viewer frames (%zu bytes, seq=%u)\n", len, seq);
    return 0;
}

int stream_pip_upload_native(const uint8_t *jpeg, size_t len) {
    if (!jpeg || len < 4 || len > PIP_MAX_BYTES) return -1;
    if (jpeg[0] != 0xff || jpeg[1] != 0xd8) return -1;
    if (jpeg[len - 2] != 0xff || jpeg[len - 1] != 0xd9) return -1;
    int jw = 0, jh = 0;
    if (!jpeg_dimensions_ok(jpeg, len, &jw, &jh)) return -1;
    uint8_t *copy = (uint8_t *)malloc(len);
    if (!copy) return -1;
    memcpy(copy, jpeg, len);

    pthread_mutex_lock(&g_mtx);
    int was_fresh = (g_len > 0 && now_ms() - g_ts < PIP_FRESH_MS);
    int was_native = g_native;
    free(g_jpeg);
    g_jpeg = copy;
    g_len = len;
    g_width = jw;
    g_height = jh;
    g_ts = now_ms();
    g_seq++;
    g_native = 1;
    uint32_t seq = g_seq;
    pthread_mutex_unlock(&g_mtx);

    if (!was_fresh || !was_native)
        slog("[native] PS5 decoder is feeding the PiP (%zu bytes, seq=%u)\n", len, seq);
    return 0;
}

void stream_pip_native_end(void) {
    pthread_mutex_lock(&g_mtx);
    int was = g_native;
    g_native = 0;
    free(g_jpeg);
    g_jpeg = NULL;
    g_len = 0;
    g_width = 0;
    g_height = 0;
    g_ts = 0;
    pthread_mutex_unlock(&g_mtx);
    if (was) slog("[native] PS5 decoder stopped feeding the PiP\n");
}

int stream_pip_native_active(void) {
    pthread_mutex_lock(&g_mtx);
    int active = g_native;
    pthread_mutex_unlock(&g_mtx);
    return active;
}

void stream_pip_clear(void) {
    pthread_mutex_lock(&g_mtx);
    int had = g_len > 0;
    g_native = 0;
    free(g_jpeg);
    g_jpeg = NULL;
    g_len = 0;
    g_width = 0;
    g_height = 0;
    g_ts = 0;
    pthread_mutex_unlock(&g_mtx);
    if (had) slog("[pip] overlay frame cleared\n");
}

int stream_pip_is_fresh(void) {
    pthread_mutex_lock(&g_mtx);
    int fresh = (g_len > 0 && now_ms() - g_ts < PIP_FRESH_MS);
    pthread_mutex_unlock(&g_mtx);
    return fresh;
}

uint32_t stream_pip_seq(void) {
    pthread_mutex_lock(&g_mtx);
    uint32_t seq = g_seq;
    pthread_mutex_unlock(&g_mtx);
    return seq;
}

void stream_pip_get_size(int *width, int *height) {
    if (width) *width = 0;
    if (height) *height = 0;
    pthread_mutex_lock(&g_mtx);
    if (width) *width = g_width;
    if (height) *height = g_height;
    pthread_mutex_unlock(&g_mtx);
}

int stream_pip_copy_jpeg(uint8_t **out, size_t *out_len) {
    if (!out || !out_len) return -1;
    *out = NULL;
    *out_len = 0;
    pthread_mutex_lock(&g_mtx);
    if (g_len == 0 || now_ms() - g_ts >= PIP_FRESH_MS) {
        pthread_mutex_unlock(&g_mtx);
        return -1;
    }
    uint8_t *copy = (uint8_t *)malloc(g_len);
    if (!copy) {
        pthread_mutex_unlock(&g_mtx);
        return -1;
    }
    memcpy(copy, g_jpeg, g_len);
    *out = copy;
    *out_len = g_len;
    pthread_mutex_unlock(&g_mtx);
    return 0;
}

int stream_pip_get_json_alloc(char **out) {
    if (!out) return -1;
    *out = NULL;

    pthread_mutex_lock(&g_mtx);
    int fresh = (g_len > 0 && now_ms() - g_ts < PIP_FRESH_MS);
    if (!fresh) {
        pthread_mutex_unlock(&g_mtx);
        char *s = (char *)malloc(10);
        if (!s) return -1;
        memcpy(s, "{\"seq\":0}", 10);
        *out = s;
        return 9;
    }

    size_t b64cap = 4u * ((g_len + 2u) / 3u) + 1u;
    char *b64 = (char *)malloc(b64cap);
    if (!b64) {
        pthread_mutex_unlock(&g_mtx);
        return -1;
    }
    int b64len = EVP_EncodeBlock((unsigned char *)b64, g_jpeg, (int)g_len);
    if (b64len < 0) {
        free(b64);
        pthread_mutex_unlock(&g_mtx);
        return -1;
    }
    size_t cap = b64cap + 64u;
    char *json = (char *)malloc(cap);
    int n = -1;
    if (json) {
        n = snprintf(json, cap, "{\"seq\":%u,\"jpeg\":\"%s\"}", g_seq, b64);
        if (n < 0 || (size_t)n >= cap) {
            free(json);
            json = NULL;
            n = -1;
        }
    }
    free(b64);
    pthread_mutex_unlock(&g_mtx);
    *out = json;
    return n;
}
