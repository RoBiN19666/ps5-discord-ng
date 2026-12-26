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

/*
 * Convert an 8-bit planar YUV420 picture (Y, Cb, Cr planes) to a letterboxed
 * RGB JPEG.  The U/V planes have their own stride (edge264 emits row-wise
 * interleaved Cb/Cr planes with a half-row offset between the two pointers).
 */
int stream_yuv420_jpeg(const uint8_t *y, int y_stride,
                       const uint8_t *u, int u_stride,
                       const uint8_t *v, int v_stride,
                       int src_w, int src_h, int dst_w, int dst_h, int quality,
                       uint8_t **out, size_t *out_len);

#ifdef __cplusplus
}
#endif

#endif
