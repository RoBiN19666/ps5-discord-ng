/* Host self-test for the shared HTTP header/Host guard helpers. */
#include <arpa/inet.h>
#include <netinet/in.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include "http_guard.h"

int main(void) {
    int ls = socket(AF_INET, SOCK_STREAM, 0);
    if (ls < 0) return 1;
    struct sockaddr_in a;
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    a.sin_port = 0;
    socklen_t alen = sizeof(a);
    if (bind(ls, (struct sockaddr *)&a, sizeof(a)) != 0 ||
        getsockname(ls, (struct sockaddr *)&a, &alen) != 0 ||
        listen(ls, 1) != 0) return 1;
    int cs = socket(AF_INET, SOCK_STREAM, 0);
    if (cs < 0 || connect(cs, (struct sockaddr *)&a, sizeof(a)) != 0) return 1;
    int as = accept(ls, NULL, NULL);
    if (as < 0) return 1;

    const char req[] =
        "POST /api/toggle HTTP/1.1\r\n"
        "hOsT: 127.0.0.1:8099  \r\n"
        "X-DNG-CSRF: 1\r\n"
        "Origin: http://192.168.1.9\r\n"
        "\r\n";
    const char *head = strstr(req, "\r\n\r\n");
    char v[64];
    int failures = 0;
    if (!head || !header_value(req, head, "Host", v, sizeof(v)) ||
        strcmp(v, "127.0.0.1:8099") != 0) {
        fprintf(stderr, "header_value Host failed: %s\n", v);
        failures++;
    }
    if (!header_value(req, head, "X-DNG-CSRF", v, sizeof(v)) || strcmp(v, "1") != 0) {
        fprintf(stderr, "header_value CSRF failed: %s\n", v);
        failures++;
    }
    if (!header_value(req, head, "Origin", v, sizeof(v)) || strcmp(v, "http://192.168.1.9") != 0) {
        fprintf(stderr, "header_value Origin failed: %s\n", v);
        failures++;
    }
    if (!header_value(req, head, "HOST", v, sizeof(v))) {
        fprintf(stderr, "case-insensitive header lookup failed\n");
        failures++;
    }
    if (!peer_is_loopback(as) || !peer_is_loopback(cs)) {
        fprintf(stderr, "loopback peer detection failed\n");
        failures++;
    }
    if (!host_is_local(as, "127.0.0.1:8099") ||
        !host_is_local(as, "127.0.0.1") ||
        !host_is_local(as, "localhost")) {
        fprintf(stderr, "local Host rejected\n");
        failures++;
    }
    if (host_is_local(as, "192.0.2.1") || host_is_local(as, "evil.example") ||
        host_is_local(as, "127.0.0.1.evil.example") || host_is_local(as, "[::1]:8099")) {
        fprintf(stderr, "non-local Host accepted\n");
        failures++;
    }
    close(cs);
    close(as);
    close(ls);
    if (failures) return 1;
    puts("http guard self-test ok");
    return 0;
}
