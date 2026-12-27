#ifndef STREAM_PIP_H
#define STREAM_PIP_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Last frame sent by the browser viewer for the on-console PiP window.
 * The PS5 does not decode H.264 here: the phone/PC browser captures a small
 * JPEG from its <video> element and uploads it. This module keeps only the
 * latest frame and hands it to the ShellUI overlay through /api/pip.
 */

/* Store a JPEG frame. Returns 0 on success (valid JPEG within size limits). */
int stream_pip_upload(const uint8_t *jpeg, size_t len);

/* The native PS5 decoder is the preferred source. While it is active, JPEGs
 * uploaded by a browser viewer are ignored; when it is stale or stops, the
 * browser relay can take over again. */
int stream_pip_upload_native(const uint8_t *jpeg, size_t len);
void stream_pip_native_end(void);
int stream_pip_native_active(void);

void stream_pip_clear(void);

/* True while a frame was received recently (3 s freshness window). */
int stream_pip_is_fresh(void);

/* Monotonic PiP frame counter (used by the lean metadata poll). */
uint32_t stream_pip_seq(void);

/* Dimensions of the current JPEG (0 if no fresh frame). */
void stream_pip_get_size(int *width, int *height);

/* {"seq":N,"jpeg":"<base64>"} while fresh, otherwise {"seq":0}.
 * Allocates a NUL-terminated buffer into *out (caller frees). */
int stream_pip_get_json_alloc(char **out);

/* Copy the current JPEG frame (caller frees) for an HTTP image response. */
int stream_pip_copy_jpeg(uint8_t **out, size_t *out_len);

#ifdef __cplusplus
}
#endif

#endif
