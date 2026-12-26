#ifndef STREAM_RTP_H
#define STREAM_RTP_H

#include <stddef.h>
#include <stdint.h>

typedef struct stream_rtp stream_rtp_t;

/* Transport encryption modes used by Discord's UDP voice/stream sockets. */
enum {
    STREAM_RTP_MODE_AES256_GCM_RTPSIZE = 0,
    STREAM_RTP_MODE_XCHACHA20_POLY1305_RTPSIZE = 1,
};

/* Per-interval video RTP/RTCP/RTX counters (video thread only). */
typedef struct {
    uint32_t video_pkts;
    uint32_t send_err;
    int      last_errno;
    uint32_t rtcp_rx;
    uint32_t rtcp_decrypt_err;
    uint32_t nack_rx;
    uint32_t rtx_tx;
    uint32_t rtx_miss;
    uint32_t rtx_throttled;
} stream_rtp_stats_t;

/* Create a locally bound UDP socket for Discord SFU ip:port.  The socket is
 * connected after stream_rtp_ip_discovery() succeeds; discovery itself must
 * accept replies that may not use the media port.
 * rtx_ssrc (0 to disable) is used for RFC 4588 video retransmissions (PT=104). */
stream_rtp_t *stream_rtp_open(const char *ip, uint16_t port,
                              uint32_t video_ssrc, uint32_t audio_ssrc,
                              uint32_t rtx_ssrc);

void stream_rtp_close(stream_rtp_t *r);

/* Run Discord 74-byte UDP IP Discovery to learn our external IP & port. */
int stream_rtp_ip_discovery(stream_rtp_t *r, uint32_t ssrc,
                            char out_ip[64], uint16_t *out_port);

/* Install the 32-byte secret_key from OP 4 SESSION_DESCRIPTION.
 * stream_rtp_set_key() is the sender-side shorthand for AES-256-GCM. */
int stream_rtp_set_key(stream_rtp_t *r, const uint8_t key[32]);
int stream_rtp_set_key_mode(stream_rtp_t *r, const uint8_t key[32], int mode);

/* Packetize an Annex-B H.264 frame (already DAVE-encrypted if DAVE active) into
 * RFC 6184 Single-NAL / FU-A RTP packets (PT=103), encrypt with aead_aes256_gcm_rtpsize,
 * and send over UDP.
 * Returns number of RTP packets sent, or <0 on error.
 */
int stream_rtp_send_h264(stream_rtp_t *r, const uint8_t *annexb, size_t len, uint32_t rtp_ts);

/* Send one Opus audio frame (already DAVE-encrypted if DAVE active) over RTP (PT=120). */
int stream_rtp_send_opus(stream_rtp_t *r, const uint8_t *opus, size_t len, uint32_t rtp_ts);

/* Non-blocking drain of incoming UDP packets (RTCP).
 * Decrypts RTCP, answers RFC 4585 generic NACKs via RFC 4588 RTX on rtx_ssrc,
 * and returns 1 if a PLI (PT=206 FMT=1) or FIR (PT=206 FMT=4) was received.
 */
int stream_rtp_poll_rtcp(stream_rtp_t *r);

/* Receive and decrypt one UDP datagram (for a receive-only/watch connection).
 * Returns 1 and fills out/out_len, 0 when the socket has no packet, or <0 on
 * a malformed/undecryptable packet. *is_rtcp distinguishes RTCP from RTP.
 * For RTP, Discord's rtpsize transport AEAD authenticates the fixed header,
 * CSRCs and the 4-byte extension preamble, while extension elements are part
 * of the encrypted payload.  The returned packet therefore has the extension
 * elements removed and the X bit cleared; padding is left for the caller. */
int stream_rtp_recv_plain(stream_rtp_t *r, uint8_t *out, size_t cap,
                          size_t *out_len, int *is_rtcp);

/* Encrypt and send a plaintext RTCP packet (header + body, no transport
 * encryption). Used for PLI/FIR keyframe requests from a viewer. */
int stream_rtp_send_rtcp_plain(stream_rtp_t *r, const uint8_t *plain, size_t len);

/* Snapshot and clear per-interval RTP/RTCP/RTX counters (video thread only). */
void stream_rtp_take_stats(stream_rtp_t *r, stream_rtp_stats_t *out);

#endif
