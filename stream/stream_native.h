#ifndef STREAM_NATIVE_H
#define STREAM_NATIVE_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * PS5-native playback of a watched Discord Go Live stream.
 *
 * H.264 access units are decoded by libSceVideodec2 and turned into the small
 * JPEG pictures that the ShellUI PiP overlay displays.  Opus packets are
 * decoded with libopus and played through libSceAudioOut.  Everything happens
 * on the console; the browser viewer is not required.
 */

void stream_native_init(void);
int stream_native_available(void);

/* Start/stop the worker threads for one watch session.  native_audio requests
 * PS5 audio output for this session (used when watching from the native Voice
 * Chat panel); the video PiP is decoded for every watch session. */
int stream_native_begin(int native_audio);
void stream_native_end(void);

/* Feed one decrypted Annex-B access unit.  sps/pps are the parameter-set NAL
 * payloads (no start code); they are prepended to keyframes. */
void stream_native_video_feed(const uint8_t *au, size_t au_len,
                              const uint8_t *sps, size_t sps_len,
                              const uint8_t *pps, size_t pps_len,
                              uint32_t pts, int idr, int disp_w, int disp_h);

/* Feed one decrypted Opus packet from the watched stream. */
void stream_native_audio_feed(const uint8_t *opus, size_t len);

/* The native decoder needs a new keyframe (queue overflow or decode error). */
int stream_native_needs_keyframe(void);
int stream_native_audio_active(void);

#ifdef __cplusplus
}
#endif

#endif
