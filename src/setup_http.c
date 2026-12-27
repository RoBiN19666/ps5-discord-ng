#include <arpa/inet.h>
#include <ifaddrs.h>
#include <netinet/in.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>

#include "qr_svg.h"
#include "remote_auth.h"
#include "setup_http.h"
#include "vault.h"
#include "version.h"
#include "web_setup.h"
#include "http_guard.h"
#include "stream_json_util.h"

typedef struct notify_request { char u[45]; char message[3075]; } notify_request_t;
int sceKernelSendNotificationRequest(int, notify_request_t *, size_t, int);

static void ps5_notify(const char *fmt, ...) {
    notify_request_t req;
    memset(&req, 0, sizeof(req));
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(req.message, sizeof(req.message), fmt, ap);
    va_end(ap);
    sceKernelSendNotificationRequest(0, &req, sizeof(req), 0);
}

static void get_lan_ip(char *out, size_t cap) {
    snprintf(out, cap, "<ps5-ip>");
    struct ifaddrs *ifa = NULL;
    if (getifaddrs(&ifa) != 0 || !ifa) return;
    for (struct ifaddrs *p = ifa; p; p = p->ifa_next) {
        if (!p->ifa_addr || p->ifa_addr->sa_family != AF_INET) continue;
        struct sockaddr_in *sin = (struct sockaddr_in *)p->ifa_addr;
        uint32_t ip = ntohl(sin->sin_addr.s_addr);
        if ((ip >> 24) == 127 || ip == 0) continue;
        inet_ntop(AF_INET, &sin->sin_addr, out, (socklen_t)cap);
        break;
    }
    freeifaddrs(ifa);
}

static void send_http(int fd, const char *status, const char *ctype, const char *body) {
    char hdr[256];
    int hlen = snprintf(hdr, sizeof(hdr),
        "HTTP/1.1 %s\r\nContent-Type: %s\r\nContent-Length: %zu\r\nConnection: close\r\n"
        "Cache-Control: no-store\r\nX-Content-Type-Options: nosniff\r\nX-Frame-Options: DENY\r\n"
        "Content-Security-Policy: frame-ancestors 'none'\r\n\r\n",
        status, ctype, strlen(body));
    (void)send(fd, hdr, (size_t)hlen, 0);
    (void)send(fd, body, strlen(body), 0);
}

static int setup_request_guard(int fd, const char *req, const char *method) {
    const char *head = strstr(req, "\r\n\r\n");
    if (!head) {
        send_http(fd, "400 Bad Request", "text/plain", "Malformed request.\n");
        return -1;
    }
    char host[128];
    if (!header_value(req, head, "Host", host, sizeof(host))) {
        send_http(fd, "400 Bad Request", "text/plain", "Missing Host header.\n");
        return -1;
    }
    if (!host_is_local(fd, host)) {
        static const char msg[] =
            "Open the sign-in page using the console's IP address, e.g. http://192.168.x.x:8099/.\n";
        send_http(fd, "403 Forbidden", "text/plain", msg);
        return -1;
    }
    int unsafe = strcmp(method, "GET") != 0 &&
                 strcmp(method, "HEAD") != 0 &&
                 strcmp(method, "OPTIONS") != 0;
    if (unsafe) {
        char val[16];
        int ok = header_value(req, head, "X-DNG-CSRF", val, sizeof(val)) &&
                 strcmp(val, "1") == 0;
        if (!ok) {
            char ignored[8];
            int has_origin = header_value(req, head, "Origin", ignored, sizeof(ignored));
            int has_referer = header_value(req, head, "Referer", ignored, sizeof(ignored));
            int has_fetch = header_value(req, head, "Sec-Fetch-Site", ignored, sizeof(ignored));
            if (!(peer_is_loopback(fd) && !has_origin && !has_referer && !has_fetch)) {
                fprintf(stderr, "[discord-ng] setup rejected %s without CSRF header\n", method);
                send_http(fd, "403 Forbidden", "application/json",
                          "{\"ok\":false,\"error\":\"csrf_required\"}");
                return -1;
            }
        }
    }
    return 0;
}

/* Read one request: headers plus the Content-Length body (a solved CAPTCHA
 * token can be several KB, more than one recv returns). Returns bytes read. */
static ssize_t read_request(int fd, char *buf, size_t cap) {
    size_t n = 0, want = 0;
    while (n + 1 < cap) {
        ssize_t r = recv(fd, buf + n, cap - 1 - n, 0);
        if (r <= 0) break;
        n += (size_t)r;
        buf[n] = '\0';
        const char *end = strstr(buf, "\r\n\r\n");
        if (!end) continue;
        if (!want) {
            const char *cl = strcasestr(buf, "\r\nContent-Length:");
            want = (size_t)(end + 4 - buf) + (cl && cl < end ? strtoul(cl + 17, NULL, 10) : 0);
        }
        if (n >= want) break;
    }
    buf[n] = '\0';
    return n ? (ssize_t)n : -1;
}

int setup_http_run(struct vault_creds *out_creds) {
    int srv = socket(AF_INET, SOCK_STREAM, 0);
    if (srv < 0) return -1;
    int one = 1;
    setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);

    int bound_port = 0;
    for (int port = SETUP_HTTP_PORT; port < SETUP_HTTP_PORT + 10; port++) {
        addr.sin_port = htons((uint16_t)port);
        if (bind(srv, (struct sockaddr *)&addr, sizeof(addr)) == 0) {
            bound_port = port;
            break;
        }
    }
    if (!bound_port || listen(srv, 4) != 0) {
        close(srv);
        return -1;
    }

    char ip[64];
    get_lan_ip(ip, sizeof(ip));
    remote_auth_start();
    ps5_notify("Discord NG %s: Open http://%s:%d to sign in", DNG_VERSION, ip, bound_port);
    fprintf(stderr, "[discord-ng] setup server listening on http://%s:%d\n", ip, bound_port);

    int done = 0, saved = 0, grace_ticks = 0;
    while (!done) {
        /* Check if QR auth completed asynchronously */
        if (!saved) {
            struct ra_snapshot snap;
            remote_auth_get_status(&snap);
            if (snap.state == RA_SUCCESS) {
                vault_zero(out_creds);
                out_creds->raw_mode = 1;
                if (remote_auth_take_result(out_creds->token, sizeof(out_creds->token),
                                            out_creds->username, sizeof(out_creds->username)) == 0) {
                    vault_save(out_creds);
                    saved = 1;
                }
            }
        }

        fd_set rfds;
        FD_ZERO(&rfds);
        FD_SET(srv, &rfds);
        struct timeval tv = { .tv_sec = 0, .tv_usec = 300000 };
        if (select(srv + 1, &rfds, NULL, NULL, &tv) <= 0) {
            /* Give the browser up to ~2.1s to receive state=4 on its next 1s poll */
            if (saved && ++grace_ticks >= 7) done = 1;
            continue;
        }

        int cli = accept(srv, NULL, NULL);
        if (cli < 0) continue;
        struct timeval ctv = { .tv_sec = 3, .tv_usec = 0 };
        setsockopt(cli, SOL_SOCKET, SO_RCVTIMEO, &ctv, sizeof(ctv));

        static char req[24576];
        if (read_request(cli, req, sizeof(req)) <= 0) { close(cli); continue; }

        char method[16] = {0};
        sscanf(req, "%15s", method);
        if (setup_request_guard(cli, req, method) != 0) {
            close(cli);
            continue;
        }

        if (strncmp(req, "GET / ", 6) == 0 || strncmp(req, "GET /index.html", 15) == 0) {
            send_http(cli, "200 OK", "text/html; charset=utf-8", WEB_SETUP_HTML);
        } else if (strncmp(req, "POST /api/qr/start", 18) == 0) {
            remote_auth_start();
            send_http(cli, "200 OK", "application/json", "{\"ok\":true}");
        } else if (strncmp(req, "GET /api/qr.svg", 15) == 0) {
            struct ra_snapshot s;
            remote_auth_get_status(&s);
            char *svg = malloc(16384);
            if (svg && s.qr_url[0] && qr_render_svg(s.qr_url, svg, 16384) > 0) {
                send_http(cli, "200 OK", "image/svg+xml", svg);
            } else {
                send_http(cli, "404 Not Found", "text/plain", "no qr");
            }
            free(svg);
        } else if (strncmp(req, "GET /api/qr/status", 18) == 0) {
            struct ra_snapshot s;
            remote_auth_get_status(&s);
            char u_esc[128], q_esc[320], e_esc[192], resp[1024];
            json_escape(s.username, u_esc, sizeof(u_esc));
            json_escape(s.qr_url, q_esc, sizeof(q_esc));
            json_escape(s.error, e_esc, sizeof(e_esc));
            snprintf(resp, sizeof(resp),
                "{\"state\":%d,\"qr_url\":\"%s\",\"username\":\"%s\",\"error\":\"%s\"}",
                (int)s.state, q_esc, u_esc, e_esc);
            send_http(cli, "200 OK", "application/json", resp);
            if (saved && s.state == RA_SUCCESS) done = 1;
        } else if (strncmp(req, "GET /api/qr/captcha", 19) == 0) {
            static char sitekey[64], rqdata[8192], sk_esc[128], rq_esc[16384], resp[16640];
            if (remote_auth_get_captcha(sitekey, sizeof(sitekey), rqdata, sizeof(rqdata)) == 0) {
                json_escape(sitekey, sk_esc, sizeof(sk_esc));
                json_escape(rqdata, rq_esc, sizeof(rq_esc));
                snprintf(resp, sizeof(resp), "{\"sitekey\":\"%s\",\"rqdata\":\"%s\"}", sk_esc, rq_esc);
                send_http(cli, "200 OK", "application/json", resp);
            } else {
                send_http(cli, "404 Not Found", "application/json", "{\"error\":\"no captcha pending\"}");
            }
        } else if (strncmp(req, "POST /api/qr/captcha", 20) == 0) {
            char *body = strstr(req, "\r\n\r\n");
            if (body) {
                body += 4;
                size_t len = strlen(body);
                while (len > 0 && (body[len - 1] == '\r' || body[len - 1] == '\n' || body[len - 1] == ' ')) len--;
                body[len] = '\0';
            }
            if (body && remote_auth_submit_captcha(body) == 0) {
                send_http(cli, "200 OK", "application/json", "{\"ok\":true}");
            } else {
                send_http(cli, "400 Bad Request", "application/json", "{\"error\":\"no captcha pending or bad token\"}");
            }
        } else if (strncmp(req, "POST /api/manual", 16) == 0) {
            const char *body = strstr(req, "\r\n\r\n");
            if (body) {
                body += 4;
                char tok[256] = {0};
                size_t len = strlen(body);
                while (len > 0 && (body[len - 1] == '\r' || body[len - 1] == '\n' || body[len - 1] == ' ')) len--;
                if (len > 10 && len < sizeof(tok)) {
                    memcpy(tok, body, len);
                    tok[len] = '\0';
                    vault_zero(out_creds);
                    out_creds->raw_mode = 1;
                    if (strncasecmp(tok, "Bearer ", 7) == 0) {
                        out_creds->raw_mode = 0;
                        snprintf(out_creds->token, sizeof(out_creds->token), "%s", tok + 7);
                    } else {
                        snprintf(out_creds->token, sizeof(out_creds->token), "%s", tok);
                    }
                    snprintf(out_creds->username, sizeof(out_creds->username), "manual");
                    vault_save(out_creds);
                    done = 1;
                    send_http(cli, "200 OK", "application/json", "{\"ok\":true}");
                } else {
                    send_http(cli, "400 Bad Request", "application/json", "{\"error\":\"invalid token\"}");
                }
            } else {
                send_http(cli, "400 Bad Request", "application/json", "{\"error\":\"no body\"}");
            }
        } else {
            send_http(cli, "404 Not Found", "text/plain", "Not Found");
        }
        close(cli);
    }

    remote_auth_stop();
    close(srv);
    ps5_notify("Discord NG: Signed in%s%s!",
               out_creds->username[0] ? " as " : "", out_creds->username);
    return 0;
}
