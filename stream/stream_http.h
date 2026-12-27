#ifndef STREAM_HTTP_H
#define STREAM_HTTP_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Run blocking HTTP control UI server on 0.0.0.0:port until stop_flag is set. */
int stream_http_run(uint16_t port, volatile int *stop_flag);

/* Sign-out handler for POST /api/logout. It writes a message for the page into
 * msg and returns 0 when the user is signed out. */
typedef int (*stream_http_logout_fn)(char *msg, size_t cap);
void stream_http_set_logout_handler(stream_http_logout_fn fn);

/* Reload SceShellUI handler for POST /api/reload_shellui. */
void stream_http_set_reload_ui_handler(stream_http_logout_fn fn);

/* Current stream playback settings, shared by the browser viewer, the native
 * PS5 player and the native Voice Chat panel. */
int stream_http_stream_volume(void);
int stream_http_stream_muted(void);
int stream_http_pip_enabled(void);
int stream_http_pip_full(void);
/* 0=small, 1=medium, 2=large, 3=full. */
int stream_http_pip_size(void);
/* Crash-recovery: disable the native PiP and persist the setting. */
void stream_http_disable_pip(void);

/* One-shot token for the Watch action of a native PS5 stream notification. */
int stream_http_notify_token_create(const char *key, char *out, size_t cap);

#ifdef __cplusplus
}
#endif

#endif
