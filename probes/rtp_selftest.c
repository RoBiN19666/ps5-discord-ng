/* Host self-test for Discord rtpsize transport decryption in stream_rtp.c.
 *
 * Build (WSL, using the x86-64 libraries from the payload build):
 *   cc -Istream -I$HOME/dave-ps5-test/prefix/include \
 *      probes/rtp_selftest.c stream/stream_rtp.c \
 *      $HOME/dave-ps5-test/prefix/lib/libcrypto.a -lstdc++ -lpthread -ldl \
 *      -o /tmp/rtp_selftest
 *
 * The reference packets use Discord's documented RTP-size AEAD layout:
 * fixed header + CSRCs (+ extension preamble) as AAD, encrypted extension
 * elements + payload + tag, and a four-byte nonce suffix.  This catches the
 * classic bug where the whole RTP header extension is treated as AAD.
 */
#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <openssl/aead.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include "stream_rtp.h"

void slog(const char *fmt, ...) {
    (void)fmt;
}

/* The static BoringSSL in the PS5 prefix was built against the PS5 libc.
 * Supply the handful of BSD libc symbols it references so the same archive
 * can be linked into this x86-64 host test. */
int *__error(void) { return &errno; }
FILE *__stdinp;
FILE *__stdoutp;
FILE *__stderrp;
int minherit(void *addr, size_t len, int value) {
    (void)addr; (void)len; (void)value;
    return 0;
}

static uint16_t be16(const uint8_t *p) {
    return (uint16_t)(((uint16_t)p[0] << 8) | p[1]);
}

static uint32_t be32(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | p[3];
}

static void put16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)v;
}

static void put32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

static int udp_server(uint16_t *port) {
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) return -1;
    struct sockaddr_in a;
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    a.sin_port = 0;
    if (bind(fd, (struct sockaddr *)&a, sizeof(a)) != 0) {
        close(fd);
        return -1;
    }
    socklen_t alen = sizeof(a);
    if (getsockname(fd, (struct sockaddr *)&a, &alen) != 0) {
        close(fd);
        return -1;
    }
    *port = ntohs(a.sin_port);
    return fd;
}

/* Answer the 74-byte IP discovery request and remember the client's address. */
static int answer_discovery(int sfd, struct sockaddr_in *client) {
    uint8_t req[128];
    socklen_t clen = sizeof(*client);
    ssize_t n = recvfrom(sfd, req, sizeof(req), 0,
                         (struct sockaddr *)client, &clen);
    if (n != 74 || req[0] != 0 || req[1] != 1) return -1;
    uint8_t resp[74];
    memset(resp, 0, sizeof(resp));
    resp[0] = 0;
    resp[1] = 2;
    put16(resp + 2, 70);
    memcpy(resp + 4, req + 4, 4);
    memcpy(resp + 8, "127.0.0.1", 10);
    put16(resp + 72, ntohs(client->sin_port));
    return sendto(sfd, resp, sizeof(resp), 0,
                  (struct sockaddr *)client, clen) == (ssize_t)sizeof(resp) ? 0 : -1;
}

static int seal_packet(const EVP_AEAD *alg, const uint8_t key[32],
                       size_t nonce_len, const uint8_t *header, size_t header_len,
                       const uint8_t *body, size_t body_len, uint32_t suffix,
                       uint8_t *out, size_t cap, size_t *out_len) {
    EVP_AEAD_CTX ctx;
    EVP_AEAD_CTX_zero(&ctx);
    if (!EVP_AEAD_CTX_init(&ctx, alg, key, 32, 16, NULL)) return -1;
    uint8_t nonce[24];
    memset(nonce, 0, sizeof(nonce));
    put32(nonce, suffix);
    size_t ct_len = 0;
    int ok = EVP_AEAD_CTX_seal(&ctx, out + header_len, &ct_len,
                               cap - header_len - 4, nonce, nonce_len,
                               body, body_len, header, header_len);
    EVP_AEAD_CTX_cleanup(&ctx);
    if (!ok) return -1;
    memcpy(out, header, header_len);
    put32(out + header_len + ct_len, suffix);
    *out_len = header_len + ct_len + 4;
    return 0;
}

static int run_case(stream_rtp_t *rtp, int sfd, struct sockaddr_in *client,
                    const EVP_AEAD *alg, int mode, const uint8_t key[32],
                    int csrc_count, int with_ext) {
    static const uint8_t payload[] = {
        0x00, 0x00, 0x00, 0x01, 0x65, 0x88, 0x84, 0x21, 0xa0, 0x11, 0x22
    };
    static const uint8_t ext_body[] = {0x51, 0xa1, 0xb2, 0x00};
    uint8_t header[32];
    memset(header, 0, sizeof(header));
    size_t base = 12u + (size_t)csrc_count * 4u;
    header[0] = (uint8_t)(0x80u | (with_ext != 0 ? 0x10u : 0u) | (uint8_t)csrc_count);
    header[1] = 103;
    put16(header + 2, 4242);
    put32(header + 4, 90000);
    put32(header + 8, 0x11223344u);
    for (int i = 0; i < csrc_count; i++) put32(header + 12 + i * 4, 0x55667700u + (uint32_t)i);
    size_t aad_len = base;
    if (with_ext != 0) {
        header[base + 0] = 0xbe;
        header[base + 1] = 0xde;
        put16(header + base + 2, (uint16_t)(with_ext == 2 ? 0 : sizeof(ext_body) / 4));
        aad_len = base + 4;
    }
    uint8_t body[64];
    size_t body_len = 0;
    if (with_ext == 1) memcpy(body + body_len, ext_body, sizeof(ext_body)), body_len += sizeof(ext_body);
    memcpy(body + body_len, payload, sizeof(payload));
    body_len += sizeof(payload);

    uint8_t wire[256];
    size_t wire_len = 0;
    if (stream_rtp_set_key_mode(rtp, key, mode) != 0) {
        fprintf(stderr, "set_key_mode failed\n");
        return 1;
    }
    size_t nonce_len = mode == STREAM_RTP_MODE_XCHACHA20_POLY1305_RTPSIZE ? 24 : 12;
    if (seal_packet(alg, key, nonce_len, header, aad_len, body, body_len,
                    0x0a0b0c0du, wire, sizeof(wire), &wire_len) != 0) {
        fprintf(stderr, "seal failed\n");
        return 1;
    }
    if (sendto(sfd, wire, wire_len, 0, (struct sockaddr *)client, sizeof(*client)) != (ssize_t)wire_len) {
        perror("sendto");
        return 1;
    }
    usleep(20000);
    uint8_t out[512];
    size_t out_len = 0;
    int is_rtcp = -1;
    int rc = stream_rtp_recv_plain(rtp, out, sizeof(out), &out_len, &is_rtcp);
    if (rc != 1) {
        fprintf(stderr, "case mode=%d csrc=%d ext=%d: recv_plain rc=%d\n", mode, csrc_count, with_ext, rc);
        return 1;
    }
    if (is_rtcp != 0 || out_len != base + sizeof(payload)) {
        fprintf(stderr, "case mode=%d csrc=%d ext=%d: bad len/is_rtcp (%zu, %d)\n",
                mode, csrc_count, with_ext, out_len, is_rtcp);
        return 1;
    }
    if (out[0] != (uint8_t)(header[0] & ~0x10u) ||
        memcmp(out + 1, header + 1, 11) != 0 || (out[0] & 0x10u) != 0 ||
        (csrc_count && memcmp(out + 12, header + 12, base - 12) != 0)) {
        fprintf(stderr, "case mode=%d csrc=%d ext=%d: bad RTP header\n", mode, csrc_count, with_ext);
        return 1;
    }
    if (memcmp(out + base, payload, sizeof(payload)) != 0) {
        fprintf(stderr, "case mode=%d csrc=%d ext=%d: payload/extension mismatch\n",
                mode, csrc_count, with_ext);
        return 1;
    }
    return 0;
}

struct discovery_ctx {
    int fd;
    struct sockaddr_in client;
    int result;
};

static void *discovery_responder(void *arg) {
    struct discovery_ctx *d = (struct discovery_ctx *)arg;
    d->result = answer_discovery(d->fd, &d->client);
    return NULL;
}

int main(void) {
    uint16_t port = 0;
    int sfd = udp_server(&port);
    if (sfd < 0) { perror("udp server"); return 1; }
    stream_rtp_t *rtp = stream_rtp_open("127.0.0.1", port, 0, 0, 0);
    if (!rtp) { fprintf(stderr, "stream_rtp_open failed\n"); return 1; }
    struct discovery_ctx disc;
    memset(&disc, 0, sizeof(disc));
    disc.fd = sfd;
    pthread_t th;
    if (pthread_create(&th, NULL, discovery_responder, &disc) != 0) {
        fprintf(stderr, "discovery thread failed\n");
        return 1;
    }
    char ip[64];
    uint16_t cport = 0;
    if (stream_rtp_ip_discovery(rtp, 0x11223344u, ip, &cport) != 0) {
        fprintf(stderr, "stream_rtp_ip_discovery failed\n");
        return 1;
    }
    pthread_join(th, NULL);
    struct sockaddr_in client = disc.client;
    if (disc.result != 0) {
        fprintf(stderr, "IP discovery exchange failed\n");
        return 1;
    }
    (void)ip; (void)cport;

    uint8_t key[32];
    for (int i = 0; i < 32; i++) key[i] = (uint8_t)(0x40 + i);
    int failures = 0;
    failures += run_case(rtp, sfd, &client, EVP_aead_aes_256_gcm(),
                         STREAM_RTP_MODE_AES256_GCM_RTPSIZE, key, 0, 0);
    failures += run_case(rtp, sfd, &client, EVP_aead_aes_256_gcm(),
                         STREAM_RTP_MODE_AES256_GCM_RTPSIZE, key, 1, 0);
    failures += run_case(rtp, sfd, &client, EVP_aead_aes_256_gcm(),
                         STREAM_RTP_MODE_AES256_GCM_RTPSIZE, key, 1, 1);
    failures += run_case(rtp, sfd, &client, EVP_aead_aes_256_gcm(),
                         STREAM_RTP_MODE_AES256_GCM_RTPSIZE, key, 1, 2);
    failures += run_case(rtp, sfd, &client, EVP_aead_xchacha20_poly1305(),
                         STREAM_RTP_MODE_XCHACHA20_POLY1305_RTPSIZE, key, 1, 1);
    stream_rtp_close(rtp);
    close(sfd);
    if (failures) {
        fprintf(stderr, "%d RTP self-test(s) failed\n", failures);
        return 1;
    }
    puts("rtp self-test ok");
    return 0;
}
