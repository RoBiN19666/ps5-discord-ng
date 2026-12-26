#include "stream_jpeg.h"

#include <stdlib.h>
#include <string.h>

#if defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wsign-compare"
#pragma GCC diagnostic ignored "-Wunused-but-set-variable"
#endif
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "stb_image_write.h"
#if defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

struct jpeg_out {
    uint8_t *data;
    size_t len;
    size_t cap;
};

static void jpeg_write(void *ctx, void *data, int size) {
    struct jpeg_out *o = (struct jpeg_out *)ctx;
    if (!o || !data || size <= 0) return;
    size_t need = o->len + (size_t)size;
    if (need > o->cap) {
        size_t ncap = o->cap ? o->cap : 32768u;
        while (ncap < need) ncap *= 2u;
        uint8_t *p = (uint8_t *)realloc(o->data, ncap);
        if (!p) return;
        o->data = p;
        o->cap = ncap;
    }
    memcpy(o->data + o->len, data, (size_t)size);
    o->len = need;
}

static inline uint8_t clamp8(int v) {
    return (uint8_t)(v < 0 ? 0 : (v > 255 ? 255 : v));
}

int stream_nv12_jpeg(const uint8_t *nv12, size_t pitch, int luma_rows,
                     int src_w, int src_h, int dst_w, int dst_h, int quality,
                     uint8_t **out, size_t *out_len) {
    if (out) *out = NULL;
    if (out_len) *out_len = 0;
    if (!nv12 || !out || !out_len || pitch <= 0 || luma_rows <= 0 ||
        src_w <= 0 || src_h <= 0 || dst_w <= 0 || dst_h <= 0) return -1;
    if ((size_t)src_w > pitch) return -1;

    uint8_t *rgb = (uint8_t *)malloc((size_t)dst_w * (size_t)dst_h * 3u);
    int *xmap = (int *)malloc((size_t)dst_w * sizeof(int));
    if (!rgb || !xmap) {
        free(rgb);
        free(xmap);
        return -1;
    }
    memset(rgb, 0, (size_t)dst_w * (size_t)dst_h * 3u);

    const double sx_scale = (double)src_w / (double)dst_w;
    const double sy_scale = (double)src_h / (double)dst_h;
    const double scale = sx_scale > sy_scale ? sx_scale : sy_scale;
    const int dw = (int)((double)src_w / scale + 0.5);
    const int dh = (int)((double)src_h / scale + 0.5);
    const int ox = (dst_w - dw) / 2;
    const int oy = (dst_h - dh) / 2;
    for (int x = 0; x < dw; x++) {
        int sx = (int)((long long)x * src_w / dw);
        if (sx < 0) sx = 0;
        if (sx >= src_w) sx = src_w - 1;
        xmap[x] = sx;
    }

    const uint8_t *uvplane = nv12 + pitch * (size_t)luma_rows;
    for (int y = 0; y < dh; y++) {
        const int dy = oy + y;
        if (dy < 0 || dy >= dst_h) continue;
        int sy = (int)((long long)y * src_h / dh);
        if (sy < 0) sy = 0;
        if (sy >= src_h) sy = src_h - 1;
        const uint8_t *yrow = nv12 + pitch * (size_t)sy;
        const uint8_t *uvrow = uvplane + pitch * (size_t)(sy / 2);
        uint8_t *orow = rgb + (size_t)dy * (size_t)dst_w * 3u;
        for (int x = 0; x < dw; x++) {
            const int dx = ox + x;
            if (dx < 0 || dx >= dst_w) continue;
            const int sx = xmap[x];
            const int c = 298 * ((int)yrow[sx] - 16) + 128;
            const int u = (int)uvrow[sx & ~1] - 128;
            const int v = (int)uvrow[sx | 1] - 128;
            const int r = (c + 459 * v) >> 8;
            const int g = (c - 55 * u - 136 * v) >> 8;
            const int b = (c + 541 * u) >> 8;
            uint8_t *p = orow + (size_t)dx * 3u;
            p[0] = clamp8(r);
            p[1] = clamp8(g);
            p[2] = clamp8(b);
        }
    }
    free(xmap);

    struct jpeg_out jo = {0};
    int ok = stbi_write_jpg_to_func(jpeg_write, &jo, dst_w, dst_h, 3, rgb,
                                    quality < 1 ? 1 : (quality > 100 ? 100 : quality));
    free(rgb);
    if (!ok || !jo.data || jo.len == 0) {
        free(jo.data);
        return -1;
    }
    *out = jo.data;
    *out_len = jo.len;
    return 0;
}

int stream_yuv420_jpeg(const uint8_t *y, int y_stride,
                       const uint8_t *u, int u_stride,
                       const uint8_t *v, int v_stride,
                       int src_w, int src_h, int dst_w, int dst_h, int quality,
                       uint8_t **out, size_t *out_len) {
    if (out) *out = NULL;
    if (out_len) *out_len = 0;
    if (!y || !u || !v || !out || !out_len || y_stride <= 0 ||
        u_stride <= 0 || v_stride <= 0 || src_w <= 0 || src_h <= 0 ||
        dst_w <= 0 || dst_h <= 0) return -1;
    if (src_w > y_stride) return -1;

    uint8_t *rgb = (uint8_t *)malloc((size_t)dst_w * (size_t)dst_h * 3u);
    int *xmap = (int *)malloc((size_t)dst_w * sizeof(int));
    if (!rgb || !xmap) {
        free(rgb);
        free(xmap);
        return -1;
    }
    memset(rgb, 0, (size_t)dst_w * (size_t)dst_h * 3u);

    const double sx_scale = (double)src_w / (double)dst_w;
    const double sy_scale = (double)src_h / (double)dst_h;
    const double scale = sx_scale > sy_scale ? sx_scale : sy_scale;
    const int dw = (int)((double)src_w / scale + 0.5);
    const int dh = (int)((double)src_h / scale + 0.5);
    const int ox = (dst_w - dw) / 2;
    const int oy = (dst_h - dh) / 2;
    for (int x = 0; x < dw; x++) {
        int sx = (int)((long long)x * src_w / dw);
        if (sx < 0) sx = 0;
        if (sx >= src_w) sx = src_w - 1;
        xmap[x] = sx;
    }

    const int cw = (src_w + 1) / 2;
    const int ch = (src_h + 1) / 2;
    for (int yy = 0; yy < dh; yy++) {
        const int dy = oy + yy;
        if (dy < 0 || dy >= dst_h) continue;
        int sy = (int)((long long)yy * src_h / dh);
        if (sy < 0) sy = 0;
        if (sy >= src_h) sy = src_h - 1;
        int cy = sy / 2;
        if (cy >= ch) cy = ch - 1;
        const uint8_t *yrow = y + (size_t)y_stride * (size_t)sy;
        const uint8_t *urow = u + (size_t)u_stride * (size_t)cy;
        const uint8_t *vrow = v + (size_t)v_stride * (size_t)cy;
        uint8_t *orow = rgb + (size_t)dy * (size_t)dst_w * 3u;
        for (int x = 0; x < dw; x++) {
            const int dx = ox + x;
            if (dx < 0 || dx >= dst_w) continue;
            const int sx = xmap[x];
            int cx = sx / 2;
            if (cx >= cw) cx = cw - 1;
            const int c = 298 * ((int)yrow[sx] - 16) + 128;
            const int cu = (int)urow[cx] - 128;
            const int cv = (int)vrow[cx] - 128;
            const int r = (c + 459 * cv) >> 8;
            const int g = (c - 55 * cu - 136 * cv) >> 8;
            const int b = (c + 541 * cu) >> 8;
            uint8_t *p = orow + (size_t)dx * 3u;
            p[0] = clamp8(r);
            p[1] = clamp8(g);
            p[2] = clamp8(b);
        }
    }
    free(xmap);

    struct jpeg_out jo = {0};
    int ok = stbi_write_jpg_to_func(jpeg_write, &jo, dst_w, dst_h, 3, rgb,
                                    quality < 1 ? 1 : (quality > 100 ? 100 : quality));
    free(rgb);
    if (!ok || !jo.data || jo.len == 0) {
        free(jo.data);
        return -1;
    }
    *out = jo.data;
    *out_len = jo.len;
    return 0;
}
