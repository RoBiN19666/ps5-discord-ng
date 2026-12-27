#ifndef DNG_HTTP_GUARD_H
#define DNG_HTTP_GUARD_H

#include <arpa/inet.h>
#include <netinet/in.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>

/* Copy one request header value. `head` points at the terminating CRLFCRLF.
 * Header names are case-insensitive; values are trimmed. */
static inline int header_value(const char *req, const char *head, const char *name,
                               char *out, size_t cap) {
    if (!req || !head || !name || !out || cap == 0) return 0;
    const char *p = strstr(req, "\r\n");
    if (!p) return 0;
    p += 2;
    size_t nlen = strlen(name);
    while (p < head) {
        const char *eol = strstr(p, "\r\n");
        if (!eol || eol > head) break;
        if ((size_t)(eol - p) > nlen && strncasecmp(p, name, nlen) == 0 && p[nlen] == ':') {
            const char *v = p + nlen + 1;
            while (v < eol && (*v == ' ' || *v == '\t')) v++;
            size_t vlen = (size_t)(eol - v);
            if (vlen >= cap) vlen = cap - 1;
            memcpy(out, v, vlen);
            out[vlen] = '\0';
            while (vlen > 0 && (out[vlen - 1] == ' ' || out[vlen - 1] == '\t'))
                out[--vlen] = '\0';
            return 1;
        }
        p = eol + 2;
    }
    return 0;
}

static inline int peer_is_loopback(int fd) {
    struct sockaddr_in peer;
    socklen_t plen = sizeof(peer);
    memset(&peer, 0, sizeof(peer));
    if (getpeername(fd, (struct sockaddr *)&peer, &plen) != 0 ||
        peer.sin_family != AF_INET)
        return 0;
    return (ntohl(peer.sin_addr.s_addr) >> 24) == 127;
}

/* The web UI is opened by IP (http://<ps5-ip>:8099/). Accepting the console's
 * own address instead of arbitrary Host names prevents a DNS-rebinding page
 * from becoming same-origin with this API. */
static inline int host_is_local(int fd, const char *host) {
    char h[128];
    if (!host || !host[0]) return 0;
    snprintf(h, sizeof(h), "%s", host);
    if (h[0] == '[') return 0; /* IPv6 listener is not enabled */
    char *colon = strrchr(h, ':');
    if (colon && strchr(h, ':') == colon) *colon = '\0'; /* strip :port */
    if (strchr(h, ':')) return 0;
    if (strcasecmp(h, "localhost") == 0) return 1;
    struct sockaddr_in local;
    socklen_t llen = sizeof(local);
    memset(&local, 0, sizeof(local));
    if (getsockname(fd, (struct sockaddr *)&local, &llen) != 0 ||
        local.sin_family != AF_INET)
        return 0;
    if (local.sin_addr.s_addr == htonl(INADDR_ANY)) {
        /* Defensive fallback for unusual socket stacks: still require an IP
         * literal, so DNS rebinding via a hostname remains blocked. */
        struct in_addr ip;
        return inet_pton(AF_INET, h, &ip) == 1;
    }
    char ip[INET_ADDRSTRLEN];
    if (!inet_ntop(AF_INET, &local.sin_addr, ip, sizeof(ip))) return 0;
    return strcmp(h, ip) == 0;
}

#endif
