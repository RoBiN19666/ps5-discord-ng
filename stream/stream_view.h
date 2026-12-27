#ifndef STREAM_VIEW_H
#define STREAM_VIEW_H

#include <stddef.h>
#include <stdint.h>

/*
 * Browser viewer for other users' Discord Go Live streams.
 *
 * The PS5 joins the stream's RTC server as a decode-only participant, decrypts
 * transport + DAVE, remuxes H.264 and Opus into fragmented MP4, and serves two
 * chunked HTTP streams (/api/watch/video.m4s and /api/watch/audio.m4s) that
 * the web page attaches to Media Source Extensions SourceBuffers.
 */

/* Start watching stream_key.  Any previous session is stopped first, and the
 * new session gets a fresh id written to *out_sid (0 on failure).  err receives
 * a human-readable message on failure.  Returns 0 when a session was started,
 * -2 when a previous session is still stopping, -1 on any other error. */
int stream_view_start_watch(const char *stream_key, int native_audio,
                            uint32_t *out_sid,
                            char *err, size_t errcap);

/* Stop the active watch session if it has id sid (0 = stop regardless).
 * Safe to call repeatedly; stale ids are ignored. */
void stream_view_stop_watch(uint32_t sid);

/* JSON metadata for the watch page.  Allocates a NUL-terminated buffer into
 * *out (caller frees with free()).  Returns its length or -1. */
int stream_view_info_json_alloc(char **out);

/* Current watched stream's display name.  Returns 0 when a name is available. */
int stream_view_get_name(char *out, size_t cap);

/* Serve /api/watch/video.m4s (audio=0) or /api/watch/audio.m4s (audio=1) on
 * an accepted connection, including the HTTP response headers.  Blocks until
 * the session ends or the client disconnects. */
void stream_view_http_stream(int fd, int audio);

#endif
