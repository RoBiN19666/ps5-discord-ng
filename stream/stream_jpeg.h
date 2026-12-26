#ifndef STREAM_JPEG_H
#define STREAM_JPEG_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Convert an 8-bit NV12 decoder picture to a letterboxed RGB JPEG.
 * nv12 points at the luma plane; its chroma plane starts at
 * nv12 + pitch * luma_rows.  src_w/src_h are the visible picture size,
 * luma_rows is the decoder's macroblock-aligned luma plane height.
 * Returns 0 and a malloc'd JPEG in *out on success.
 */
int stream_nv12_jpeg(const uint8_t *nv12, size_t pitch, int luma_rows,
                     int src_w, int src_h, int dst_w, int dst_h, int quality,
                     uint8_t **out, size_t *out_len);

#ifdef __cplusplus
}
#endif

#endif
