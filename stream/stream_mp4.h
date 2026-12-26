#ifndef STREAM_MP4_H
#define STREAM_MP4_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Minimal fragmented-MP4 writer for the browser watch page.
 *
 * The watch path decodes Discord Go Live into raw H.264 Annex-B access units
 * and raw Opus packets.  The page plays them through Media Source Extensions
 * (MSE), one SourceBuffer per track, so each track gets its own fMP4 stream:
 * an init segment followed by moof+mdat fragments.
 *
 * The track timescales are fixed at 90000 (video) and sample_rate (audio).
 * Timestamps passed here are already in those timescales and relative to the
 * same origin for both tracks, which is what keeps A/V aligned in MSE.
 */

/* Build the init segment for an H.264 video track.
 * sps/pps are raw NAL units (no Annex-B start code).  width/height are the
 * presentation dimensions; pass 0 to let the browser use the SPS. */
int stream_mp4_video_init(const uint8_t *sps, size_t sps_len,
                          const uint8_t *pps, size_t pps_len,
                          uint32_t width, uint32_t height,
                          uint8_t **out, size_t *out_len);

/* Build the init segment for an Opus audio track (48 kHz by default). */
int stream_mp4_audio_init(uint32_t sample_rate, uint32_t channels,
                          uint8_t **out, size_t *out_len);

/* Build one moof+mdat fragment for an Annex-B H.264 access unit.
 * key is non-zero for an IDR access unit.  seq increments per fragment. */
int stream_mp4_video_fragment(const uint8_t *annexb, size_t len,
                              uint64_t dts, uint32_t duration, int key,
                              uint32_t seq, uint8_t **out, size_t *out_len);

/* Build one moof+mdat fragment for one raw Opus packet. */
int stream_mp4_audio_fragment(const uint8_t *opus, size_t len,
                              uint64_t dts, uint32_t duration,
                              uint32_t seq, uint8_t **out, size_t *out_len);

/* Parse an H.264 SPS NAL unit (raw, without start code).  Fills the profile
 * bytes used in the MSE codec string and, when possible, the cropped
 * dimensions.  Returns 0 on success. */
int stream_mp4_parse_sps(const uint8_t *sps, size_t len,
                         uint8_t *profile, uint8_t *compat, uint8_t *level,
                         uint32_t *width, uint32_t *height);

/* Free a buffer returned by any function above. */
void stream_mp4_free(void *p);

#ifdef __cplusplus
}
#endif

#endif
