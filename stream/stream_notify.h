#ifndef STREAM_NOTIFY_H
#define STREAM_NOTIFY_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Show a native PS5 notification for a stream started by another user.
 * stream_key is the Discord stream key used by the Watch action. */
void stream_notify_stream_started(const char *name, const char *stream_key);

/* Disable the custom interactive toast for this payload run.  Used by the
 * ShellUI crash-recovery path while the user re-verifies the feature. */
void stream_notify_set_enabled(int on);

/* Build the native notification JSON without touching the console.  Non-empty
 * tokens add one-shot full-screen and PiP Watch actions.  Returns 0 on success. */
int stream_notify_build_json(const char *name, const char *stream_key,
                             const char *token_full, const char *token_pip,
                             int have_icon,
                             char *out, size_t cap);

#ifdef __cplusplus
}
#endif

#endif
