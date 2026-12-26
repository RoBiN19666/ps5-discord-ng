/* Host-side test for the Discord UDP IP-discovery retry path.
 *
 * A local UDP peer drops the first request, then answers the retry after
 * sending a couple of unrelated datagrams.  The discovery helper must keep
 * polling, drain the junk packets, and return the real response. */
#include "stream_rtp.h"

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

void slog(const char *fmt, ...) {
    (void)fmt;
}

/* The prefix BoringSSL targets the PS5 libc; supply its BSD-only symbols. */
int *__error(void) { return &errno; }
FILE *__stdinp;
FILE *__stdoutp;
FILE *__stderrp;
int minherit(void *addr, size_t len, int value) {
    (void)addr; (void)len; (void)value;
    return 0;
}

struct local_peer {
    int fd;
    uint16_t port;
};

static void put_be16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)v;
}

static void put_be32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

static void *peer_thread(void *arg) {
    struct local_peer *peer = (struct local_peer *)arg;
    struct sockaddr_in from;
    socklen_t from_len = sizeof(from);
    uint8_t buf[128];
    uint32_t ssrc = 0;

    /* Drop the first request. */
    ssize_t n = recvfrom(peer->fd, buf, sizeof(buf), 0,
                         (struct sockaddr *)&from, &from_len);
    if (n >= 8) memcpy(&ssrc, buf + 4, 4);
    (void)ssrc;

    /* Answer the retry.  Send a couple of wrong datagrams first to exercise
     * the drain loop. */
    from_len = sizeof(from);
    recvfrom(peer->fd, buf, sizeof(buf), 0,
             (struct sockaddr *)&from, &from_len);
    uint8_t junk[10] = {0};
    junk[1] = 0x03;
    sendto(peer->fd, junk, sizeof(junk), 0,
           (struct sockaddr *)&from, from_len);

    uint8_t resp[74];
    memset(resp, 0, sizeof(resp));
    put_be16(resp + 0, 2);
    put_be16(resp + 2, 70);
    memcpy(resp + 4, buf + 4, 4);
    memcpy(resp + 8, "203.0.113.7", 11);
    put_be16(resp + 72, 12345);
    /* Answer from a different source port.  The discovery socket is still
     * unconnected at this point and must accept that reply. */
    int alt = socket(AF_INET, SOCK_DGRAM, 0);
    if (alt < 0) return NULL;
    sendto(alt, junk, sizeof(junk), 0,
           (struct sockaddr *)&from, from_len);
    sendto(alt, resp, sizeof(resp), 0,
           (struct sockaddr *)&from, from_len);
    close(alt);
    return NULL;
}

int main(void) {
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) { perror("socket"); return 1; }

    struct sockaddr_in local;
    memset(&local, 0, sizeof(local));
    local.sin_family = AF_INET;
    local.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    local.sin_port = 0;
    if (bind(fd, (struct sockaddr *)&local, sizeof(local)) != 0) {
        perror("bind");
        return 1;
    }
    socklen_t slen = sizeof(local);
    if (getsockname(fd, (struct sockaddr *)&local, &slen) != 0) {
        perror("getsockname");
        return 1;
    }

    struct local_peer peer = { fd, ntohs(local.sin_port) };
    pthread_t th;
    if (pthread_create(&th, NULL, peer_thread, &peer) != 0) {
        perror("pthread_create");
        return 1;
    }

    stream_rtp_t *rtp = stream_rtp_open("127.0.0.1", peer.port, 0, 0x11223344, 0);
    if (!rtp) { puts("stream_rtp_open failed"); return 1; }

    char ip[64] = {0};
    uint16_t port = 0;
    int rc = stream_rtp_ip_discovery(rtp, 0x11223344, ip, &port);

    pthread_join(th, NULL);
    stream_rtp_close(rtp);
    close(fd);

    if (rc != 0) {
        puts("discovery failed");
        return 1;
    }
    if (strcmp(ip, "203.0.113.7") != 0 || port != 12345) {
        printf("wrong result: %s:%u\n", ip, (unsigned)port);
        return 1;
    }
    puts("rtp discovery self-test ok");
    return 0;
}
