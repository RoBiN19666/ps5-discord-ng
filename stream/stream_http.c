#include "stream_http.h"
#include "stream_gw.h"
#include "stream_native.h"
#include "stream_pip.h"
#include "stream_notify.h"
#include "pad_monitor.h"
#include "stream_json_util.h"
#include "http_guard.h"
#include "stream_view.h"
#include "stream_sfx.h"
#include "stream_log.h"
#include "update_check.h"
#include "version.h"
#include "web_panel.h"
#include "web_watch.h"

#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <unistd.h>
#include <time.h>

#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif

#define HTTP_MAX_CLIENTS 64
static atomic_int g_http_clients;

extern const unsigned char dng_notify_icon[];
extern const unsigned char dng_notify_icon_end[];

static const char *state_str(stream_state_t s) {
    switch (s) {
        case STREAM_STATE_IDLE:       return "idle";
        case STREAM_STATE_CONNECTING: return "connecting";
        case STREAM_STATE_LIVE:       return "live";
        case STREAM_STATE_STOPPING:   return "stopping";
        case STREAM_STATE_ERROR:      return "error";
        default:                      return "unknown";
    }
}

static int g_ov_loaded = 0;
static int g_ov_enabled = 1;
static int g_ov_show_self = 1;
static int g_ov_chat = 1;
static int g_ov_sfx = 1;
static char g_ov_pos[16] = "topRight";
static char g_pip_pos[16] = "bottomRight";
static char g_pip_size[16] = "medium";
static int g_pip_zoom = 100;
static int g_pip_pan_x = 0;
static int g_pip_pan_y = 0;
static volatile int g_pip_full = 0;
static int g_pip_enabled = 1;
static int g_stream_volume = 80;
static int g_stream_muted = 0;
static volatile int g_ac_app_active = 0;
static pthread_mutex_t g_cfg_mtx = PTHREAD_MUTEX_INITIALIZER;

/* One-shot Watch tokens for native PS5 stream notifications.  The local
 * browser is opened by the notification action; this token proves that the
 * request came from that notification instead of an arbitrary web page. */
#define NOTIFY_TOKEN_SLOTS 8
#define NOTIFY_TOKEN_TTL 1800
struct notify_watch_token {
    char token[24];
    char key[192];
    time_t expires;
};
static struct notify_watch_token g_notify_tokens[NOTIFY_TOKEN_SLOTS];
static pthread_mutex_t g_notify_token_mtx = PTHREAD_MUTEX_INITIALIZER;
static uint64_t g_notify_token_nonce;

static void notify_token_random_hex(char out[17]) {
    unsigned char bytes[8];
    int ok = 0;
    FILE *fp = fopen("/dev/urandom", "rb");
    if (fp) {
        ok = fread(bytes, 1, sizeof(bytes), fp) == sizeof(bytes);
        fclose(fp);
    }
    if (!ok) {
        uint64_t x = (uint64_t)time(NULL) ^ ((uint64_t)getpid() << 32) ^
                     (++g_notify_token_nonce * 0x9e3779b97f4a7c15ULL);
        memcpy(bytes, &x, sizeof(bytes));
    }
    static const char hex[] = "0123456789abcdef";
    for (int i = 0; i < 8; i++) {
        out[i * 2] = hex[bytes[i] >> 4];
        out[i * 2 + 1] = hex[bytes[i] & 0x0f];
    }
    out[16] = '\0';
}

int stream_http_notify_token_create(const char *key, char *out, size_t cap) {
    if (!key || !*key || !out || cap < 17) return -1;
    char tok[17];
    notify_token_random_hex(tok);
    time_t now = time(NULL);
    pthread_mutex_lock(&g_notify_token_mtx);
    int slot = -1;
    for (int i = 0; i < NOTIFY_TOKEN_SLOTS; i++) {
        if (!g_notify_tokens[i].token[0] || g_notify_tokens[i].expires <= now) {
            slot = i;
            break;
        }
    }
    if (slot < 0) slot = 0;
    snprintf(g_notify_tokens[slot].token, sizeof(g_notify_tokens[slot].token), "%s", tok);
    snprintf(g_notify_tokens[slot].key, sizeof(g_notify_tokens[slot].key), "%s", key);
    g_notify_tokens[slot].expires = now + NOTIFY_TOKEN_TTL;
    pthread_mutex_unlock(&g_notify_token_mtx);
    snprintf(out, cap, "%s", tok);
    return 0;
}

static int notify_token_take(const char *tok, char *key, size_t cap) {
    if (!tok || !*tok || !key || cap == 0) return -1;
    time_t now = time(NULL);
    int found = -1;
    pthread_mutex_lock(&g_notify_token_mtx);
    for (int i = 0; i < NOTIFY_TOKEN_SLOTS; i++) {
        if (g_notify_tokens[i].token[0] &&
            strcmp(g_notify_tokens[i].token, tok) == 0 &&
            g_notify_tokens[i].expires > now) {
            snprintf(key, cap, "%s", g_notify_tokens[i].key);
            g_notify_tokens[i].token[0] = '\0';
            g_notify_tokens[i].key[0] = '\0';
            found = 0;
            break;
        }
    }
    pthread_mutex_unlock(&g_notify_token_mtx);
    return found;
}

static void html_escape(const char *in, char *out, size_t cap) {
    if (!out || cap == 0) return;
    size_t o = 0;
    if (in) {
        for (const unsigned char *p = (const unsigned char *)in; *p && o + 1 < cap; p++) {
            const char *rep = NULL;
            if (*p == '&') rep = "&amp;";
            else if (*p == '<') rep = "&lt;";
            else if (*p == '>') rep = "&gt;";
            else if (*p == '"') rep = "&quot;";
            if (rep) {
                size_t rl = strlen(rep);
                if (o + rl >= cap) break;
                memcpy(out + o, rep, rl);
                o += rl;
            } else {
                out[o++] = (char)*p;
            }
        }
    }
    out[o] = '\0';
}

/* Must be called with g_cfg_mtx held. */
static void ov_load_cfg_locked(void) {
    if (g_ov_loaded) return;
    g_ov_loaded = 1;
    FILE *fp = fopen("/data/discord-ng/overlay.cfg", "r");
    if (!fp) return;
    int en = 1, sl = 1, ch = 1;
    char pos[16] = "topRight";
    char ppos[16] = "";
    char psize[16] = "";
    int pipEn = 1;
    int vol = 80, mute = 0;
    int sfx = 1;
    int zoom = 100;
    int panx = 0, pany = 0;
    int n = fscanf(fp, "%d %d %15s %d %15s %15s %d %d %d %d %d %d %d",
                   &en, &sl, pos, &ch, ppos, psize, &pipEn, &vol, &mute, &sfx, &zoom,
                   &panx, &pany);
    if (n >= 2) {
        g_ov_enabled = en ? 1 : 0;
        g_ov_show_self = sl ? 1 : 0;
        if (n >= 4) g_ov_chat = ch ? 1 : 0;
        if (strcmp(pos, "topRight") == 0 || strcmp(pos, "topLeft") == 0 ||
            strcmp(pos, "bottomRight") == 0 || strcmp(pos, "bottomLeft") == 0) {
            snprintf(g_ov_pos, sizeof(g_ov_pos), "%s", pos);
        }
        if (n >= 5 && (strcmp(ppos, "topRight") == 0 || strcmp(ppos, "topLeft") == 0 ||
                       strcmp(ppos, "bottomRight") == 0 || strcmp(ppos, "bottomLeft") == 0)) {
            snprintf(g_pip_pos, sizeof(g_pip_pos), "%s", ppos);
        }
        if (n >= 6 && (strcmp(psize, "small") == 0 || strcmp(psize, "medium") == 0 ||
                       strcmp(psize, "large") == 0 || strcmp(psize, "full") == 0)) {
            snprintf(g_pip_size, sizeof(g_pip_size), "%s", psize);
            g_pip_full = strcmp(psize, "full") == 0;
        }
        if (n >= 7) g_pip_enabled = pipEn ? 1 : 0;
        if (n >= 8) g_stream_volume = vol < 0 ? 0 : (vol > 100 ? 100 : vol);
        if (n >= 9) g_stream_muted = mute ? 1 : 0;
        if (n >= 10) g_ov_sfx = sfx ? 1 : 0;
        if (n >= 11) g_pip_zoom = zoom < 100 ? 100 : (zoom > 200 ? 200 : zoom);
        if (n >= 12) g_pip_pan_x = panx < -100 ? -100 : (panx > 100 ? 100 : panx);
        if (n >= 13) g_pip_pan_y = pany < -100 ? -100 : (pany > 100 ? 100 : pany);
    }
    fclose(fp);
    stream_sfx_set_enabled(g_ov_sfx);
}

static void ov_load_cfg(void) {
    pthread_mutex_lock(&g_cfg_mtx);
    ov_load_cfg_locked();
    pthread_mutex_unlock(&g_cfg_mtx);
}

/* Must be called with g_cfg_mtx held. */
static void ov_save_cfg_locked(void) {
    FILE *fp = fopen("/data/discord-ng/overlay.cfg", "w");
    if (!fp) return;
    fprintf(fp, "%d %d %s %d %s %s %d %d %d %d %d %d %d\n", g_ov_enabled, g_ov_show_self, g_ov_pos,
            g_ov_chat, g_pip_pos, g_pip_size, g_pip_enabled, g_stream_volume, g_stream_muted,
            g_ov_sfx, g_pip_zoom, g_pip_pan_x, g_pip_pan_y);
    fclose(fp);
}

int stream_http_stream_volume(void) {
    pthread_mutex_lock(&g_cfg_mtx);
    ov_load_cfg_locked();
    int v = g_stream_volume;
    pthread_mutex_unlock(&g_cfg_mtx);
    return v;
}

int stream_http_stream_muted(void) {
    pthread_mutex_lock(&g_cfg_mtx);
    ov_load_cfg_locked();
    int v = g_stream_muted;
    pthread_mutex_unlock(&g_cfg_mtx);
    return v;
}

int stream_http_pip_full(void) {
    pthread_mutex_lock(&g_cfg_mtx);
    ov_load_cfg_locked();
    int v = g_pip_full;
    pthread_mutex_unlock(&g_cfg_mtx);
    return v;
}

int stream_http_pip_size(void) {
    pthread_mutex_lock(&g_cfg_mtx);
    ov_load_cfg_locked();
    int v = 1;
    if (strcmp(g_pip_size, "small") == 0) v = 0;
    else if (strcmp(g_pip_size, "large") == 0) v = 2;
    else if (strcmp(g_pip_size, "full") == 0) v = 3;
    pthread_mutex_unlock(&g_cfg_mtx);
    return v;
}

void stream_http_disable_pip(void) {
    pthread_mutex_lock(&g_cfg_mtx);
    ov_load_cfg_locked();
    g_pip_enabled = 0;
    ov_save_cfg_locked();
    pthread_mutex_unlock(&g_cfg_mtx);
    stream_pip_clear();
}

int stream_http_pip_enabled(void) {
    pthread_mutex_lock(&g_cfg_mtx);
    ov_load_cfg_locked();
    int v = g_pip_enabled;
    pthread_mutex_unlock(&g_cfg_mtx);
    return v;
}

#define HOME_STREAM_CFG "/data/discord-ng/home_stream.cfg"

static void home_stream_load_cfg(void) {
    FILE *fp = fopen(HOME_STREAM_CFG, "r");
    if (!fp) return;
    int on = 0;
    if (fscanf(fp, "%d", &on) == 1) stream_gw_set_home_stream(on);
    fclose(fp);
}

static void home_stream_save_cfg(int on) {
    FILE *fp = fopen(HOME_STREAM_CFG, "w");
    if (!fp) return;
    fprintf(fp, "%d\n", on ? 1 : 0);
    fclose(fp);
}

#define VOICE_CLIPS_CFG "/data/discord-ng/voice_clips.cfg"

static void voice_clips_load_cfg(void) {
    FILE *fp = fopen(VOICE_CLIPS_CFG, "r");
    if (!fp) return;
    int on = 0;
    if (fscanf(fp, "%d", &on) == 1) stream_gw_set_voice_clips(on);
    fclose(fp);
}

static void voice_clips_save_cfg(int on) {
    FILE *fp = fopen(VOICE_CLIPS_CFG, "w");
    if (!fp) return;
    fprintf(fp, "%d\n", on ? 1 : 0);
    fclose(fp);
}

static int http_send_all(int fd, const void *data, size_t len) {
    const uint8_t *p = (const uint8_t *)data;
    size_t off = 0;
    while (off < len) {
        ssize_t n = send(fd, p + off, len - off, MSG_NOSIGNAL);
        if (n > 0) { off += (size_t)n; continue; }
        if (n < 0 && errno == EINTR) continue;
        return 0;
    }
    return 1;
}

static void send_http(int fd, int code, const char *ctype, const char *body, size_t blen) {
    const char *reason = "Bad Request";
    if (code == 200) reason = "OK";
    else if (code == 204) reason = "No Content";
    else if (code == 403) reason = "Forbidden";
    else if (code == 404) reason = "Not Found";
    else if (code == 405) reason = "Method Not Allowed";
    else if (code == 409) reason = "Conflict";
    else if (code == 429) reason = "Too Many Requests";
    else if (code == 500) reason = "Internal Server Error";
    else if (code == 503) reason = "Service Unavailable";
    char hdr[320];
    int hlen = snprintf(hdr, sizeof(hdr),
        "HTTP/1.1 %d %s\r\n"
        "Content-Type: %s\r\n"
        "Content-Length: %zu\r\n"
        "Cache-Control: no-store\r\n"
        "X-Content-Type-Options: nosniff\r\n"
        "X-Frame-Options: DENY\r\n"
        "Content-Security-Policy: frame-ancestors 'none'\r\n"
        "Connection: close\r\n\r\n",
        code, reason, ctype, blen);
    if (hlen > 0) {
        if ((size_t)hlen >= sizeof(hdr)) hlen = (int)sizeof(hdr) - 1;
        if (!http_send_all(fd, hdr, (size_t)hlen)) return;
    }
    if (blen > 0) http_send_all(fd, body, blen);
}

/* Never pass snprintf's would-have-written length straight to send_http():
 * once a format grows, that would read past the stack buffer. */
static void send_json_snprintf(int fd, int code, const char *buf, size_t cap, int n) {
    if (n < 0) n = 0;
    if ((size_t)n >= cap) n = (int)cap - 1;
    send_http(fd, code, "application/json", buf, (size_t)n);
}

static int g_preset_idx = 3; /* default: 3 = 1080p60 */
static const struct { uint32_t w, h, fps, bps; } G_PRESETS[] = {
    { 1280,  720, 30,  5000000 },
    { 1280,  720, 60,  8000000 },
    { 1920, 1080, 30,  8000000 },
    { 1920, 1080, 60, 10000000 },
    { 1280,  720, 30,  2500000 },
    { 2560, 1440, 30, 12000000 },
    { 2560, 1440, 60, 15000000 },
    { 3840, 2160, 30, 15000000 },
    { 3840, 2160, 60, 20000000 },
};
#define N_PRESETS ((int)(sizeof(G_PRESETS) / sizeof(G_PRESETS[0])))

#define QUALITY_CFG "/data/discord-ng/quality.cfg"

static void quality_save_cfg(void);

static void quality_load_cfg(void) {
    FILE *fp = fopen(QUALITY_CFG, "r");
    if (!fp) return;
    char line[64];
    int p = -1, ver = 1;
    if (fgets(line, sizeof(line), fp)) {
        if (line[0] == 'v' && sscanf(line + 1, "%d", &ver) == 1)
            (void)fscanf(fp, "%d", &p);
        else
            (void)sscanf(line, "%d", &p);
    }
    fclose(fp);
    if (p < 0 || p >= N_PRESETS) return;
    if (ver < 2) {
        /* Pre-merge preset order had 1440p60 at 5, 4K60 at 6, 1440p30 at 7
         * and 4K30 at 8. Map that to the current order once, so existing
         * consoles keep the same quality after the upstream update. */
        static const int old_to_new[9] = {0, 1, 2, 3, 4, 6, 8, 5, 7};
        if (p < (int)(sizeof(old_to_new) / sizeof(old_to_new[0])) && old_to_new[p] < N_PRESETS) {
            int np = old_to_new[p];
            if (np != p) slog("[http] migrated stream quality preset %d -> %d\n", p, np);
            p = np;
        }
    }
    g_preset_idx = p;
    if (ver < 2) quality_save_cfg();
    slog("[http] stream quality preset loaded: %d\n", g_preset_idx);
}

static void quality_save_cfg(void) {
    FILE *fp = fopen(QUALITY_CFG, "w");
    if (!fp) return;
    fprintf(fp, "v2\n%d\n", g_preset_idx);
    fclose(fp);
}

/* Find `key=` at the start of a query parameter, never inside another name
 * (so "enabled=" cannot match "pip_enabled="). */
static const char *qparam_value(const char *path, const char *key) {
    size_t klen = strlen(key);
    const char *q = strchr(path, '?');
    if (!q) return NULL;
    const char *p = q + 1;
    while (*p) {
        const char *amp = strchr(p, '&');
        size_t flen = amp ? (size_t)(amp - p) : strlen(p);
        if (flen > klen && p[klen] == '=' && !strncmp(p, key, klen))
            return p + klen + 1;
        if (!amp) break;
        p = amp + 1;
    }
    return NULL;
}

static uint32_t parse_qparam(const char *path, const char *key, uint32_t def) {
    const char *p = qparam_value(path, key);
    if (!p) return def;
    char *end = NULL;
    uint32_t v = (uint32_t)strtoul(p, &end, 10);
    return (end != p) ? v : def;
}

static int parse_qint(const char *path, const char *key, int def) {
    const char *p = qparam_value(path, key);
    if (!p) return def;
    char *end = NULL;
    long v = strtol(p, &end, 10);
    if (end == p) return def;
    return (int)v;
}

static void parse_qstr(const char *path, const char *key, char *out, size_t cap) {
    out[0] = '\0';
    const char *p = qparam_value(path, key);
    if (!p) return;
    size_t n = 0;
    while (*p && *p != '&' && *p != ' ' && n + 1 < cap) {
        if (*p == '%' && p[1] && p[2]) {
            char hx[3] = { p[1], p[2], 0 };
            out[n++] = (char)strtoul(hx, NULL, 16);
            p += 3;
        } else {
            out[n++] = (*p == '+') ? ' ' : *p;
            p++;
        }
    }
    out[n] = '\0';
}

static int valid_discord_id(const char *s, size_t min_len, size_t max_len) {
    if (!s) return 0;
    size_t n = strlen(s);
    if (n < min_len || n > max_len) return 0;
    for (size_t i = 0; i < n; i++)
        if (!isdigit((unsigned char)s[i])) return 0;
    return 1;
}

/* No LAN password is required (the UI is meant to be usable from a phone on
 * the same network), so this is a CSRF/Origin gate rather than authentication:
 *  - the Host header must name the console IP;
 *  - state-changing requests need X-DNG-CSRF: 1. A browser cannot add that
 *    header cross-origin because the server sends no CORS grants;
 *  - the native ShellUI fetches loopback without an Origin/Referer, so that
 *    trusted local path remains usable.
 * A LAN tool can still speak the API directly; that is an accepted trade-off
 * of not requiring a password. */
static int http_request_guard(int fd, const char *req, const char *method, const char *path) {
    const char *head = strstr(req, "\r\n\r\n");
    if (!head) {
        send_http(fd, 400, "application/json", "{\"ok\":false}", 12);
        return -1;
    }
    char host[128];
    if (!header_value(req, head, "Host", host, sizeof(host))) {
        send_http(fd, 400, "text/plain", "Missing Host header.\n", 21);
        return -1;
    }
    if (!host_is_local(fd, host)) {
        slog("[http] rejected Host=%s (open the panel by the console IP)\n", host);
        static const char host_msg[] =
            "Open this page using the console's IP address, e.g. http://192.168.x.x:8099/.\n";
        send_http(fd, 403, "text/plain",
                  host_msg, sizeof(host_msg) - 1);
        return -1;
    }

    int unsafe = strcmp(method, "GET") != 0 &&
                 strcmp(method, "HEAD") != 0 &&
                 strcmp(method, "OPTIONS") != 0;
    /* These GETs reserve the single viewer slot and can be launched by a
     * cross-origin <video>/<img>; the real MSE viewer always sends the header
     * through its fetch wrapper. */
    if (strcmp(path, "/api/watch/video.m4s") == 0 ||
        strcmp(path, "/api/watch/audio.m4s") == 0)
        unsafe = 1;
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
                slog("[http] rejected %s without CSRF header origin=%d referer=%d fetch=%d\n",
                     method, has_origin, has_referer, has_fetch);
                send_http(fd, 403, "application/json",
                          "{\"ok\":false,\"error\":\"csrf_required\"}", 36);
                return -1;
            }
        }
    }
    return 0;
}

static stream_http_logout_fn g_logout_fn;
static stream_http_logout_fn g_reload_ui_fn;

void stream_http_set_logout_handler(stream_http_logout_fn fn) { g_logout_fn = fn; }
void stream_http_set_reload_ui_handler(stream_http_logout_fn fn) { g_reload_ui_fn = fn; }

static void handle_client(int cfd) {
    char req[4096];
    struct timeval tv = { .tv_sec = 2, .tv_usec = 0 };
    setsockopt(cfd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    ssize_t n = 0;
    while ((size_t)n < sizeof(req) - 1) {
        ssize_t r = recv(cfd, req + n, sizeof(req) - 1 - (size_t)n, 0);
        if (r <= 0) break;
        n += r;
        req[n] = '\0';
        if (strstr(req, "\r\n\r\n")) break;
    }
    if (n <= 0) { close(cfd); return; }
    req[n] = '\0';

    char method[16] = {0}, path[256] = {0};
    sscanf(req, "%15s %255s", method, path);

    if (http_request_guard(cfd, req, method, path) != 0) {
        close(cfd);
        return;
    }

    /* The browser PiP relay uploads a whole JPEG body, unlike the other
     * small control requests. Read Content-Length bytes before routing. */
    if (strcmp(method, "POST") == 0 && strcmp(path, "/api/pip/upload") == 0) {
        char *hend = strstr(req, "\r\n\r\n");
        if (!hend) {
            send_http(cfd, 400, "application/json", "{\"ok\":false}", 12);
            close(cfd);
            return;
        }
        size_t header_len = (size_t)(hend - req) + 4;
        const char *clp = strcasestr(req, "\r\nContent-Length:");
        long clen = clp ? strtol(clp + strlen("\r\nContent-Length:"), NULL, 10) : -1;
        if (clen <= 0 || clen > 512L * 1024L || header_len > (size_t)n) {
            send_http(cfd, 400, "application/json", "{\"ok\":false}", 12);
            close(cfd);
            return;
        }
        uint8_t *body = (uint8_t *)malloc((size_t)clen);
        if (!body) {
            send_http(cfd, 500, "application/json", "{\"ok\":false}", 12);
            close(cfd);
            return;
        }
        size_t have = (size_t)n > header_len ? (size_t)n - header_len : 0;
        if (have > (size_t)clen) have = (size_t)clen;
        if (have) memcpy(body, req + header_len, have);
        while (have < (size_t)clen) {
            ssize_t r = recv(cfd, body + have, (size_t)clen - have, 0);
            if (r <= 0) break;
            have += (size_t)r;
        }
        int ok = (have == (size_t)clen) && stream_pip_upload(body, (size_t)clen) == 0;
        free(body);
        if (ok) send_http(cfd, 200, "application/json", "{\"ok\":true}", 11);
        else    send_http(cfd, 400, "application/json", "{\"ok\":false}", 12);
        close(cfd);
        return;
    }

    if (strcmp(method, "OPTIONS") == 0) {
        send_http(cfd, 204, "text/plain", "", 0);
    } else if (strcmp(path, "/api/noop") == 0) {
        send_http(cfd, 200, "application/json", "{}", 2);
    } else if (strcmp(method, "POST") == 0 && strcmp(path, "/api/overlay/launch") == 0) {
        int rc = pad_monitor_launch_voice_overlay();
        const char *body = rc == 0 ? "{\"ok\":true}" : "{\"ok\":false}";
        send_http(cfd, rc == 0 ? 200 : 409, "application/json", body, strlen(body));
        close(cfd);
        return;
    } else if (strcmp(method, "POST") == 0 && strcmp(path, "/api/actioncards/restart") == 0) {
        int rc = pad_monitor_restart_control_center();
        const char *body = rc == 0 ? "{\"ok\":true}" : "{\"ok\":false}";
        send_http(cfd, rc == 0 ? 200 : 409, "application/json", body, strlen(body));
        close(cfd);
        return;
    } else if (strcmp(method, "POST") == 0 && strncmp(path, "/api/notify/testlaunch", 22) == 0) {
        char key[192] = {0}, mode[16] = {0}, token[32] = {0}, uri[320] = {0};
        parse_qstr(path, "key", key, sizeof(key));
        parse_qstr(path, "mode", mode, sizeof(mode));
        if (!key[0] || stream_http_notify_token_create(key, token, sizeof(token)) != 0) {
            send_http(cfd, 400, "application/json", "{\"ok\":false}", 12);
            close(cfd);
            return;
        }
        snprintf(uri, sizeof(uri), "psgm:play?id=NPXS40036&dng_t=%s&dng_mode=%s",
                 token, strcmp(mode, "pip") == 0 ? "pip" : "full");
        int rc = pad_monitor_launch_uri(uri);
        const char *body = rc == 0 ? "{\"ok\":true}" : "{\"ok\":false}";
        send_http(cfd, rc == 0 ? 200 : 409, "application/json", body, strlen(body));
        close(cfd);
        return;
    } else if (strcmp(method, "POST") == 0 && strcmp(path, "/api/notify/resend") == 0) {
        char key[192] = {0}, name[128] = {0};
        if (!stream_gw_get_current_stream(key, sizeof(key), name, sizeof(name))) {
            send_http(cfd, 409, "application/json", "{\"ok\":false}", 12);
            close(cfd);
            return;
        }
        stream_notify_stream_started(name, key);
        slog("[notify] resent Watch notification for key=%s\n", key);
        send_http(cfd, 200, "application/json", "{\"ok\":true}", 11);
        close(cfd);
        return;
    } else if (strcmp(method, "GET") == 0 && strncmp(path, "/api/clientlog", 14) == 0 &&
               (path[14] == '\0' || path[14] == '?')) {
        char msg[240] = {0};
        parse_qstr(path, "m", msg, sizeof(msg));
        if (msg[0]) {
            if (strstr(msg, "ac appstate")) {
                if (strstr(msg, "inactive") || strstr(msg, "background") ||
                    strstr(msg, "uninitialized")) g_ac_app_active = 0;
                else if (strstr(msg, "active")) g_ac_app_active = 1;
            }
            slog("[client] %s\n", msg);
        }
        send_http(cfd, 200, "application/json", "{\"ok\":true}", 11);
        close(cfd);
        return;
    } else if (strcmp(method, "GET") == 0 && strncmp(path, "/api/notify/watch", 17) == 0 &&
               (path[17] == '\0' || path[17] == '?')) {
        char tok[32] = {0}, key[192] = {0};
        char mode[16] = {0};
        parse_qstr(path, "t", tok, sizeof(tok));
        parse_qstr(path, "mode", mode, sizeof(mode));
        if (notify_token_take(tok, key, sizeof(key)) != 0) {
            static const char expired[] =
                "<!doctype html><meta charset=utf-8><meta name=viewport content=\"width=device-width,initial-scale=1\">"
                "<title>Watch link expired</title><style>body{margin:0;background:#0b0d10;color:#f2f3f5;"
                "font:16px/1.5 -apple-system,Segoe UI,Roboto,Arial,sans-serif;display:flex;align-items:center;"
                "justify-content:center;min-height:100vh}.card{max-width:560px;margin:24px;padding:28px;"
                "background:#1d2126;border:1px solid #2b3138;border-radius:16px}h1{margin:0 0 10px;font-size:22px}"
                "p{margin:0;color:#a3a7ae}</style><div class=card><h1>This Watch link has expired</h1>"
                "<p>Start streaming again and use the new notification, or open the stream from Discord Go Live.</p></div>";
            send_http(cfd, 404, "text/html; charset=utf-8", expired, sizeof(expired) - 1);
            close(cfd);
            return;
        }
        char name[128] = {0}, ename[512] = {0}, err[256] = {0};
        stream_gw_get_stream_name(key, name, sizeof(name));
        if (!name[0]) snprintf(name, sizeof(name), "the stream");
        html_escape(name, ename, sizeof(ename));
        const char *want_mode = mode[0] ? mode : "full";
        if (strcmp(want_mode, "full") == 0 || strcmp(want_mode, "pip") == 0) {
            pthread_mutex_lock(&g_cfg_mtx);
            ov_load_cfg_locked();
            snprintf(g_pip_size, sizeof(g_pip_size), "%s",
                     strcmp(want_mode, "full") == 0 ? "full" : "small");
            g_pip_enabled = 1;
            ov_save_cfg_locked();
            pthread_mutex_unlock(&g_cfg_mtx);
            slog("[notify] Watch action mode=%s\n", want_mode);
        }
        uint32_t sid = 0;
        int rc = stream_view_start_watch(key, 1, &sid, err, sizeof(err));
        if (rc != 0) {
            char eerr[512] = {0};
            html_escape(err[0] ? err : "The stream could not be started.", eerr, sizeof(eerr));
            char page[4096];
            snprintf(page, sizeof(page),
                "<!doctype html><meta charset=utf-8><meta name=viewport content=\"width=device-width,initial-scale=1\">"
                "<title>Discord • stream</title><style>body{margin:0;background:#0b0d10;color:#f2f3f5;"
                "font:16px/1.5 -apple-system,Segoe UI,Roboto,Arial,sans-serif;display:flex;align-items:center;"
                "justify-content:center;min-height:100vh}.card{max-width:600px;margin:24px;padding:28px;"
                "background:#1d2126;border:1px solid #2b3138;border-radius:16px}h1{margin:0 0 10px;font-size:23px}"
                "p{margin:0 0 18px;color:#a3a7ae}.badge{display:inline-block;background:#5865f2;color:#fff;"
                "padding:3px 9px;border-radius:6px;font-weight:700;font-size:12px;letter-spacing:.04em}</style>"
                "<div class=card><span class=badge>DISCORD</span><h1>%s</h1><p>%s</p>"
                "<p>Open Game Base and use the Go Live / Streams menu to try again.</p></div>",
                ename, eerr);
            send_http(cfd, 409, "text/html; charset=utf-8", page, strlen(page));
            close(cfd);
            return;
        }
        slog("[notify] Watch action started stream key=%s sid=%u\n", key, sid);
        char page[4096];
        snprintf(page, sizeof(page),
            "<!doctype html><meta charset=utf-8><meta name=viewport content=\"width=device-width,initial-scale=1\">"
            "<title>Discord • watching</title><style>body{margin:0;background:#0b0d10;color:#f2f3f5;"
            "font:16px/1.5 -apple-system,Segoe UI,Roboto,Arial,sans-serif;display:flex;align-items:center;"
            "justify-content:center;min-height:100vh}.card{max-width:600px;margin:24px;padding:28px;"
            "background:#1d2126;border:1px solid #2b3138;border-radius:16px}h1{margin:0 0 10px;font-size:23px}"
            "p{margin:0 0 16px;color:#a3a7ae}.badge{display:inline-block;background:#5865f2;color:#fff;"
            "padding:3px 9px;border-radius:6px;font-weight:700;font-size:12px;letter-spacing:.04em}"
            "button{border:0;border-radius:10px;background:#5865f2;color:#fff;font:inherit;font-weight:700;"
            "padding:11px 18px;margin-top:8px}</style>"
            "<div class=card><span class=badge>DISCORD</span><h1>Watching %s</h1>"
            "<p>The stream is opening %s. Press the PS button to open Game Base; "
            "the stream stays active while you play.</p>"
            "<button onclick=\"window.close()\">Close</button></div>"
            "<script>setTimeout(function(){try{window.close();}catch(e){}},1500);</script>",
            ename, strcmp(want_mode, "full") == 0 ? "in full screen" : "in the PS5 PiP window");
        send_http(cfd, 200, "text/html; charset=utf-8", page, strlen(page));
        close(cfd);
        return;
    } else if (strcmp(path, "/") == 0 || strncmp(path, "/index", 6) == 0) {
        send_http(cfd, 200, "text/html; charset=utf-8", WEB_PANEL_HTML, sizeof(WEB_PANEL_HTML) - 1);
    } else if (strcmp(path, "/discord.png") == 0) {
        const unsigned char *icon = dng_notify_icon;
        size_t ilen = (size_t)(dng_notify_icon_end - dng_notify_icon);
        if (ilen > 0) send_http(cfd, 200, "image/png", (const char *)icon, ilen);
        else send_http(cfd, 404, "text/plain", "Not Found", 9);
    } else if (strcmp(path, "/api/log") == 0 || strncmp(path, "/api/log?", 9) == 0) {
        int prev = strstr(path, "prev=1") != NULL;
        const char *lpath = prev ? DNG_LOG_PATH ".prev" : DNG_LOG_PATH;
        const char *fname = prev ? "discord-ng.prev.log" : "discord-ng.log";
        FILE *lf = fopen(lpath, "rb");
        if (!lf) {
            send_http(cfd, 404, "text/plain", "Log file not found.\n", 20);
        } else {
            fseek(lf, 0, SEEK_END);
            long sz = ftell(lf);
            if (sz < 0) sz = 0;
            if (sz > 2 * 1024 * 1024) { fseek(lf, sz - 2 * 1024 * 1024, SEEK_SET); sz = 2 * 1024 * 1024; }
            else fseek(lf, 0, SEEK_SET);
            char *lbuf = (char *)malloc((size_t)sz + 1);
            if (lbuf) {
                size_t got = fread(lbuf, 1, (size_t)sz, lf);
                char hdr[320];
                int hlen = snprintf(hdr, sizeof(hdr),
                    "HTTP/1.1 200 OK\r\n"
                    "Content-Type: text/plain; charset=utf-8\r\n"
                    "Content-Disposition: attachment; filename=\"%s\"\r\n"
                    "Content-Length: %zu\r\n"
                    "X-Content-Type-Options: nosniff\r\n"
                    "X-Frame-Options: DENY\r\n"
                    "Content-Security-Policy: frame-ancestors 'none'\r\n"
                    "Connection: close\r\n\r\n", fname, got);
                send(cfd, hdr, (size_t)hlen, MSG_NOSIGNAL);
                size_t sent = 0;
                while (sent < got) {
                    ssize_t w = send(cfd, lbuf + sent, got - sent, MSG_NOSIGNAL);
                    if (w <= 0) break;
                    sent += (size_t)w;
                }
                free(lbuf);
            }
            fclose(lf);
        }
    } else if (strncmp(path, "/watch", 6) == 0) {
        send_http(cfd, 200, "text/html; charset=utf-8", WEB_WATCH_HTML, sizeof(WEB_WATCH_HTML) - 1);
    } else if (strcmp(path, "/api/watch/streams") == 0) {
        char *sbuf = NULL;
        int slen = stream_gw_get_streams_json_alloc(&sbuf);
        if (slen >= 0 && sbuf) send_http(cfd, 200, "application/json", sbuf, (size_t)slen);
        else send_http(cfd, 500, "application/json", "{\"streams\":[]}", strlen("{\"streams\":[]}"));
        free(sbuf);
    } else if (strcmp(method, "POST") == 0 && strncmp(path, "/api/watch/sync", 15) == 0 &&
               (path[15] == '\0' || path[15] == '?')) {
        char chan[32] = {0};
        parse_qstr(path, "channel", chan, sizeof(chan));
        int rc = stream_gw_request_call_sync(chan);
        const char *body = rc == 0 ? "{\"ok\":true}" : "{\"ok\":false}";
        send_http(cfd, rc == 0 ? 200 : 400, "application/json", body, strlen(body));
    } else if (strcmp(method, "POST") == 0 && strncmp(path, "/api/watch/start", 16) == 0) {
        char key[192];
        parse_qstr(path, "key", key, sizeof(key));
        int native_audio = parse_qparam(path, "native", 0) ? 1 : 0;
        char err[256] = {0};
        uint32_t sid = 0;
        int rc = stream_view_start_watch(key, native_audio, &sid, err, sizeof(err));
        for (char *p = err; *p; p++) {
            if (*p == '"' || *p == '\\' || (unsigned char)*p < 0x20) *p = ' ';
        }
        if (rc != -2)
            slog("[http] watch start key=%s rc=%d%s%s\n", key, rc,
                 rc ? " error=" : "", rc ? err : "");
        char resp[400];
        int rlen;
        if (rc == 0) {
            rlen = snprintf(resp, sizeof(resp), "{\"ok\":true,\"sid\":%u}", sid);
        } else if (rc == -2) {
            rlen = snprintf(resp, sizeof(resp),
                            "{\"ok\":false,\"busy\":true,\"retry\":true,\"error\":\"%s\"}", err);
        } else {
            rlen = snprintf(resp, sizeof(resp), "{\"ok\":false,\"error\":\"%s\"}",
                            err[0] ? err : "Could not start watching");
        }
        send_json_snprintf(cfd, rc == 0 ? 200 : (rc == -2 ? 409 : 400),
                           resp, sizeof(resp), rlen);
    } else if (strcmp(method, "POST") == 0 && strcmp(path, "/api/watch/stop") == 0) {
        stream_view_stop_watch(0);
        send_http(cfd, 200, "application/json", "{\"ok\":true}", 11);
    } else if (strcmp(method, "POST") == 0 && strncmp(path, "/api/watch/stop?", 16) == 0) {
        uint32_t sid = parse_qparam(path, "sid", 0);
        stream_view_stop_watch(sid);
        send_http(cfd, 200, "application/json", "{\"ok\":true}", 11);
    } else if (strcmp(path, "/api/watch/info") == 0) {
        char *ibuf = NULL;
        int ilen = stream_view_info_json_alloc(&ibuf);
        if (ilen >= 0 && ibuf) send_http(cfd, 200, "application/json", ibuf, (size_t)ilen);
        else send_http(cfd, 500, "application/json", "{\"active\":false}", strlen("{\"active\":false}"));
        free(ibuf);
    } else if (strcmp(path, "/api/watch/video.m4s") == 0) {
        stream_view_http_stream(cfd, 0);
        close(cfd);
        return;
    } else if (strcmp(path, "/api/watch/audio.m4s") == 0) {
        stream_view_http_stream(cfd, 1);
        close(cfd);
        return;
    } else if (strncmp(path, "/api/pip", 8) == 0 &&
               (path[8] == '\0' || path[8] == '?')) {
        if (qparam_value(path, "meta")) {
            char meta[1024], name[128], jname[1024];
            int sysui = stream_gw_system_ui_state();
            if (g_ac_app_active) sysui = 1;
            if (pad_monitor_ps_menu_open()) sysui = 1;
            int seen = stream_gw_system_ui_seen();
            int pip_w = 0, pip_h = 0;
            stream_pip_get_size(&pip_w, &pip_h);
            name[0] = '\0';
            stream_view_get_name(name, sizeof(name));
            json_escape(name, jname, sizeof(jname));
            int mlen = snprintf(meta, sizeof(meta),
                                "{\"seq\":%u,\"system_ui\":%s,\"system_ui_known\":%s,"
                                "\"system_ui_seen\":%s,\"width\":%d,\"height\":%d,"
                                "\"pad_ps_seq\":%u,\"pad_menu\":%s,\"name\":\"%s\"}",
                                stream_pip_seq(), sysui == 1 ? "true" : "false",
                                sysui >= 0 ? "true" : "false",
                                seen ? "true" : "false", pip_w, pip_h,
                                pad_monitor_ps_seq(),
                                pad_monitor_ps_menu_open() ? "true" : "false", jname);
            if (mlen > 0) send_json_snprintf(cfd, 200, meta, sizeof(meta), mlen);
            else send_http(cfd, 500, "application/json", "{\"seq\":0}", strlen("{\"seq\":0}"));
        } else {
            char *pbuf = NULL;
            int plen = stream_pip_get_json_alloc(&pbuf);
            if (plen >= 0 && pbuf) send_http(cfd, 200, "application/json", pbuf, (size_t)plen);
            else send_http(cfd, 500, "application/json", "{\"seq\":0}", strlen("{\"seq\":0}"));
            free(pbuf);
        }
    } else if (strncmp(path, "/api/pip.jpg", 12) == 0 &&
               (path[12] == '\0' || path[12] == '?')) {
        uint8_t *jpg = NULL;
        size_t jlen = 0;
        if (stream_pip_copy_jpeg(&jpg, &jlen) == 0 && jpg && jlen) {
            static int first_logged;
            static unsigned long long img_count;
            static uint64_t img_t0;
            if (!first_logged++) {
                slog("[pip] serving first JPEG over HTTP (%zu bytes)\n", jlen);
            }
            struct timespec its;
            clock_gettime(CLOCK_MONOTONIC, &its);
            uint64_t now = (uint64_t)its.tv_sec * 1000ULL + (uint64_t)(its.tv_nsec / 1000000ULL);
            if (!img_t0) img_t0 = now;
            img_count++;
            if ((img_count % 60ULL) == 0 && now > img_t0) {
                slog("[pip] HTTP JPEG frames=%llu avg_fps=%.1f\n", img_count,
                     (double)img_count * 1000.0 / (double)(now - img_t0));
            }
            send_http(cfd, 200, "image/jpeg", (const char *)jpg, jlen);
            free(jpg);
        } else {
            send_http(cfd, 503, "text/plain", "no frame", 8);
        }
    } else if (strcmp(method, "POST") == 0 && strncmp(path, "/api/pip/clear", 14) == 0 &&
               (path[14] == '\0' || path[14] == '?')) {
        stream_pip_clear();
        send_http(cfd, 200, "application/json", "{\"ok\":true}", 11);
    } else if (strcmp(path, "/api/status") == 0) {
        stream_status_t st;
        update_info_t ui;
        stream_gw_get_status(&st);
        update_check_get(&ui);
        char e_user[384], e_uid[192], e_guild[192], e_chan[192];
        char e_gtid[96], e_title[768], e_err[768];
        char e_lv[192], e_lt[192], e_url[960];
        json_escape(st.username, e_user, sizeof(e_user));
        json_escape(st.user_id, e_uid, sizeof(e_uid));
        json_escape(st.guild_id, e_guild, sizeof(e_guild));
        json_escape(st.channel_id, e_chan, sizeof(e_chan));
        json_escape(st.game_title_id, e_gtid, sizeof(e_gtid));
        json_escape(st.game_title, e_title, sizeof(e_title));
        json_escape(st.last_error, e_err, sizeof(e_err));
        json_escape(ui.latest_version, e_lv, sizeof(e_lv));
        json_escape(ui.latest_tag, e_lt, sizeof(e_lt));
        json_escape(ui.release_url, e_url, sizeof(e_url));
        char json_buf[8192];
        int jlen = snprintf(json_buf, sizeof(json_buf),
            "{\"version\":\"%s\",\"gw_connected\":%s,\"username\":\"%s\",\"user_id\":\"%s\","
            "\"guild_id\":\"%s\",\"channel_id\":\"%s\",\"in_voice\":%s,"
            "\"game_title_id\":\"%s\",\"game_title\":\"%s\","
            "\"state\":\"%s\",\"paused\":%s,\"preset\":%d,\"last_error\":\"%s\","
            "\"width\":%u,\"height\":%u,\"fps\":%u,\"bitrate\":%u,"
            "\"dave_version\":%u,\"viewer_count\":%u,"
            "\"video_frames\":%llu,\"video_keyframes\":%llu,\"video_bytes\":%llu,"
            "\"audio_packets\":%llu,\"audio_bytes\":%llu,"
            "\"live_video_kbps\":%u,\"live_fps\":%u,\"vc_bridge_ready\":%s,\"home_stream\":%s,\"voice_clips\":%s,"
            "\"update_available\":%s,\"latest_version\":\"%s\",\"latest_tag\":\"%s\",\"update_url\":\"%s\"}",
            DNG_VERSION_FULL, st.gw_connected ? "true" : "false", e_user, e_uid,
            e_guild, e_chan, st.in_voice ? "true" : "false",
            e_gtid, e_title,
            state_str(st.state), st.paused ? "true" : "false", g_preset_idx, e_err,
            st.width, st.height, st.fps, st.bitrate,
            (unsigned)st.dave_version, st.viewer_count,
            (unsigned long long)st.video_frames,
            (unsigned long long)st.video_keyframes,
            (unsigned long long)st.video_bytes,
            (unsigned long long)st.audio_packets,
            (unsigned long long)st.audio_bytes,
            st.live_video_kbps, st.live_fps, st.vc_bridge_ready ? "true" : "false",
            stream_gw_get_home_stream() ? "true" : "false",
            stream_gw_get_voice_clips() ? "true" : "false",
            ui.update_available ? "true" : "false",
            e_lv, e_lt, e_url);
        send_json_snprintf(cfd, 200, json_buf, sizeof(json_buf), jlen);
    } else if (strcmp(method, "POST") == 0 && strncmp(path, "/api/toggle", 11) == 0) {
        stream_status_t st;
        stream_gw_get_status(&st);
        if (st.state == STREAM_STATE_LIVE || st.state == STREAM_STATE_CONNECTING) {
            slog("[http] POST /api/toggle -> stop (state=%s)\n", state_str(st.state));
            stream_gw_request_stop();
            send_http(cfd, 200, "application/json", "{\"ok\":true,\"action\":\"stop\"}", 27);
        } else {
            int p = g_preset_idx;
            if (p < 0 || p >= N_PRESETS) p = 3;
            int rc = stream_gw_request_start(G_PRESETS[p].w, G_PRESETS[p].h,
                                             G_PRESETS[p].fps, G_PRESETS[p].bps);
            slog("[http] POST /api/toggle -> start preset=%d rc=%d in_voice=%d gw=%d\n",
                 p, rc, st.in_voice, st.gw_connected);
            const char *resp = (rc == 0) ? "{\"ok\":true,\"action\":\"start\"}" : "{\"ok\":false}";
            send_http(cfd, 200, "application/json", resp, strlen(resp));
        }
    } else if (strcmp(method, "POST") == 0 && strncmp(path, "/api/home_stream?", 17) == 0) {
        int on = parse_qparam(path, "on", 0) ? 1 : 0;
        stream_gw_set_home_stream(on);
        home_stream_save_cfg(on);
        char resp[48];
        int rlen = snprintf(resp, sizeof(resp), "{\"ok\":true,\"home_stream\":%s}", on ? "true" : "false");
        send_json_snprintf(cfd, 200, resp, sizeof(resp), rlen);
    } else if (strcmp(method, "POST") == 0 && strncmp(path, "/api/voice_clips?", 17) == 0) {
        int on = parse_qparam(path, "on", 0) ? 1 : 0;
        stream_gw_set_voice_clips(on);
        voice_clips_save_cfg(on);
        char resp[48];
        int rlen = snprintf(resp, sizeof(resp), "{\"ok\":true,\"voice_clips\":%s}", on ? "true" : "false");
        send_json_snprintf(cfd, 200, resp, sizeof(resp), rlen);
    } else if (strcmp(method, "POST") == 0 && strncmp(path, "/api/preset", 11) == 0) {
        int p = (int)parse_qparam(path, "i", 99);
        if (p == 99) p = (g_preset_idx + 1) % N_PRESETS;
        if (p >= 0 && p < N_PRESETS) g_preset_idx = p;
        quality_save_cfg();
        slog("[http] POST %s -> preset=%d\n", path, g_preset_idx);
        char resp[64];
        int rlen = snprintf(resp, sizeof(resp), "{\"ok\":true,\"preset\":%d}", g_preset_idx);
        send_json_snprintf(cfd, 200, resp, sizeof(resp), rlen);
    } else if (strcmp(method, "POST") == 0 && strncmp(path, "/api/start", 10) == 0) {
        uint32_t w   = parse_qparam(path, "w", 1280);
        uint32_t h   = parse_qparam(path, "h", 720);
        uint32_t fps = parse_qparam(path, "fps", 30);
        uint32_t bps = parse_qparam(path, "bps", 5000000);
        int found = 0;
        for (int i = 0; i < N_PRESETS; i++) {
            if (G_PRESETS[i].w == w && G_PRESETS[i].h == h &&
                G_PRESETS[i].fps == fps && G_PRESETS[i].bps == bps) {
                found = 1;
                if (g_preset_idx != i) {
                    g_preset_idx = i;
                    quality_save_cfg();
                }
                break;
            }
        }
        if (!found) {
            send_http(cfd, 400, "application/json",
                      "{\"ok\":false,\"error\":\"unsupported_preset\"}", 41);
        } else {
            int rc = stream_gw_request_start(w, h, fps, bps);
            const char *resp = (rc == 0) ? "{\"ok\":true}" : "{\"ok\":false}";
            send_http(cfd, 200, "application/json", resp, strlen(resp));
        }
    } else if (strcmp(method, "POST") == 0 && strncmp(path, "/api/stop", 9) == 0) {
        stream_gw_request_stop();
        send_http(cfd, 200, "application/json", "{\"ok\":true}", 11);
    } else if (strncmp(path, "/api/channels", 13) == 0 &&
               (path[13] == '\0' || path[13] == '?')) {
        if (strcmp(method, "POST") == 0 && strstr(path, "refresh=1"))
            stream_gw_refresh_channels();
        char *cbuf = NULL;
        int clen = stream_gw_get_channels_json_alloc(&cbuf);
        if (clen >= 0 && cbuf) {
            send_http(cfd, 200, "application/json", cbuf, (size_t)clen);
        } else {
            send_http(cfd, 500, "application/json", "{\"guilds\":[]}", 13);
        }
        free(cbuf);
    } else if (strcmp(method, "POST") == 0 && strncmp(path, "/api/vc/join", 12) == 0) {
        char gid[48], cid[48];
        parse_qstr(path, "guild", gid, sizeof(gid));
        parse_qstr(path, "channel", cid, sizeof(cid));
        if ((gid[0] && !valid_discord_id(gid, 1, 24)) || !valid_discord_id(cid, 1, 24)) {
            send_http(cfd, 400, "application/json",
                      "{\"ok\":false,\"error\":\"invalid_channel\"}", 38);
        } else {
            uint32_t seq = stream_gw_request_vc_join(gid, cid);
            char resp[64];
            int rlen = snprintf(resp, sizeof(resp), "{\"ok\":%s,\"seq\":%u}",
                                seq ? "true" : "false", seq);
            send_json_snprintf(cfd, seq ? 200 : 400, resp, sizeof(resp), rlen);
        }
    } else if (strcmp(method, "POST") == 0 && strncmp(path, "/api/vc/leave", 13) == 0) {
        uint32_t seq = stream_gw_request_vc_leave();
        char resp[64];
        int rlen = snprintf(resp, sizeof(resp), "{\"ok\":true,\"seq\":%u}", seq);
        send_json_snprintf(cfd, 200, resp, sizeof(resp), rlen);
    } else if (strcmp(path, "/api/vc_cmd") == 0) {
        char jbuf[256];
        int jlen = stream_gw_get_vc_cmd_json(jbuf, sizeof(jbuf));
        if (jlen >= 0) send_http(cfd, 200, "application/json", jbuf, (size_t)jlen);
        else send_http(cfd, 200, "application/json", "{\"seq\":0,\"action\":\"\"}", 21);
    } else if (strcmp(method, "POST") == 0 && strncmp(path, "/api/vc_cmd/ack", 15) == 0) {
        uint32_t seq = parse_qparam(path, "seq", 0);
        int ok = (int)parse_qparam(path, "ok", 1);
        char err[96];
        parse_qstr(path, "err", err, sizeof(err));
        for (char *p = err; *p; p++)
            if ((unsigned char)*p < 0x20 || *p == 0x7f) *p = ' ';
        stream_gw_ack_vc_cmd(seq, ok, err);
        send_http(cfd, 200, "application/json", "{\"ok\":true}", 11);
    } else if (strcmp(method, "POST") == 0 && strncmp(path, "/api/sfx/test", 13) == 0) {
        char cue[24] = {0};
        parse_qstr(path, "cue", cue, sizeof(cue));
        int id = -1;
        if (strcmp(cue, "join") == 0) id = STREAM_SFX_JOIN;
        else if (strcmp(cue, "leave") == 0) id = STREAM_SFX_LEAVE;
        else if (strcmp(cue, "stream_start") == 0 || strcmp(cue, "start") == 0)
            id = STREAM_SFX_STREAM_START;
        else if (strcmp(cue, "stream_end") == 0 || strcmp(cue, "end") == 0)
            id = STREAM_SFX_STREAM_END;
        char resp[96];
        int rlen = 0;
        if (id < 0) {
            rlen = snprintf(resp, sizeof(resp),
                            "{\"ok\":false,\"error\":\"invalid_cue\"}");
            send_json_snprintf(cfd, 400, resp, sizeof(resp), rlen);
        } else if (!stream_sfx_enabled()) {
            rlen = snprintf(resp, sizeof(resp),
                            "{\"ok\":false,\"error\":\"sfx_disabled\"}");
            send_json_snprintf(cfd, 409, resp, sizeof(resp), rlen);
        } else {
            stream_sfx_play(id);
            rlen = snprintf(resp, sizeof(resp), "{\"ok\":true,\"cue\":\"%s\"}", cue);
            send_json_snprintf(cfd, 200, resp, sizeof(resp), rlen);
        }
    } else if (strncmp(path, "/api/overlay", 12) == 0 && (path[12] == '\0' || path[12] == '?')) {
        int snap_enabled, snap_show_self, snap_chat, snap_sfx, snap_pip_enabled;
        int snap_volume, snap_muted, snap_pip_zoom, snap_pip_pan_x, snap_pip_pan_y;
        char snap_pos[16], snap_pip_pos[16], snap_pip_size[16];
        pthread_mutex_lock(&g_cfg_mtx);
        ov_load_cfg_locked();
        if (strcmp(method, "POST") == 0 && path[12] == '?') {
            if (qparam_value(path, "enabled")) g_ov_enabled = parse_qparam(path, "enabled", 1) ? 1 : 0;
            if (qparam_value(path, "self"))    g_ov_show_self = parse_qparam(path, "self", 1) ? 1 : 0;
            if (qparam_value(path, "chat"))    g_ov_chat = parse_qparam(path, "chat", 1) ? 1 : 0;
            if (qparam_value(path, "sfx")) {
                g_ov_sfx = parse_qparam(path, "sfx", 1) ? 1 : 0;
                stream_sfx_set_enabled(g_ov_sfx);
            }
            char pbuf[24] = {0};
            parse_qstr(path, "pos", pbuf, sizeof(pbuf));
            if (pbuf[0]) {
                if (strcmp(pbuf, "topRight") == 0 || strcmp(pbuf, "topLeft") == 0 ||
                    strcmp(pbuf, "bottomRight") == 0 || strcmp(pbuf, "bottomLeft") == 0) {
                    snprintf(g_ov_pos, sizeof(g_ov_pos), "%s", pbuf);
                }
            }
            char ppbuf[24] = {0};
            parse_qstr(path, "pip_pos", ppbuf, sizeof(ppbuf));
            if (strcmp(ppbuf, "topRight") == 0 || strcmp(ppbuf, "topLeft") == 0 ||
                strcmp(ppbuf, "bottomRight") == 0 || strcmp(ppbuf, "bottomLeft") == 0) {
                snprintf(g_pip_pos, sizeof(g_pip_pos), "%s", ppbuf);
            }
            char psbuf[24] = {0};
            parse_qstr(path, "pip_size", psbuf, sizeof(psbuf));
            if (strcmp(psbuf, "small") == 0 || strcmp(psbuf, "medium") == 0 ||
                strcmp(psbuf, "large") == 0 || strcmp(psbuf, "full") == 0) {
                snprintf(g_pip_size, sizeof(g_pip_size), "%s", psbuf);
                g_pip_full = strcmp(psbuf, "full") == 0;
            }
            if (qparam_value(path, "pip_enabled")) {
                g_pip_enabled = parse_qparam(path, "pip_enabled", 1) ? 1 : 0;
            }
            if (qparam_value(path, "pip_zoom")) {
                uint32_t v = parse_qparam(path, "pip_zoom", 100);
                g_pip_zoom = v < 100 ? 100 : (v > 200 ? 200 : (int)v);
            }
            if (qparam_value(path, "pip_pan_x")) {
                int v = parse_qint(path, "pip_pan_x", 0);
                g_pip_pan_x = v < -100 ? -100 : (v > 100 ? 100 : v);
            }
            if (qparam_value(path, "pip_pan_y")) {
                int v = parse_qint(path, "pip_pan_y", 0);
                g_pip_pan_y = v < -100 ? -100 : (v > 100 ? 100 : v);
            }
            if (qparam_value(path, "volume")) {
                uint32_t v = parse_qparam(path, "volume", 80);
                g_stream_volume = v > 100 ? 100 : (int)v;
            }
            if (qparam_value(path, "muted")) {
                g_stream_muted = parse_qparam(path, "muted", 0) ? 1 : 0;
            }
            ov_save_cfg_locked();
        }
        snap_enabled = g_ov_enabled;
        snap_show_self = g_ov_show_self;
        snap_chat = g_ov_chat;
        snap_sfx = g_ov_sfx;
        snap_pip_enabled = g_pip_enabled;
        snap_volume = g_stream_volume;
        snap_muted = g_stream_muted;
        snap_pip_zoom = g_pip_zoom;
        snap_pip_pan_x = g_pip_pan_x;
        snap_pip_pan_y = g_pip_pan_y;
        snprintf(snap_pos, sizeof(snap_pos), "%s", g_ov_pos);
        snprintf(snap_pip_pos, sizeof(snap_pip_pos), "%s", g_pip_pos);
        snprintf(snap_pip_size, sizeof(snap_pip_size), "%s", g_pip_size);
        pthread_mutex_unlock(&g_cfg_mtx);

        stream_status_t st;
        stream_gw_get_status(&st);
        int in_game = (st.game_title_id[0] != '\0');
        int ov_sup = (access("/system_ex/rnps/apps/NPXS40297/manifest.json", F_OK) == 0);
        char msgs[2048] = "[]";
        if (snap_chat) stream_gw_get_chat_toasts_json(msgs, sizeof(msgs));
        char *live = NULL;
        stream_gw_get_live_names_json_alloc(&live);
        const char *live_json = live ? live : "[]";
        int sysui = stream_gw_system_ui_state();
        if (g_ac_app_active) sysui = 1;
        if (pad_monitor_ps_menu_open()) sysui = 1;
        char resp[4096];
        int rlen = snprintf(resp, sizeof(resp),
            "{\"supported\":%s,\"enabled\":%s,\"pos\":\"%s\",\"show_self\":%s,\"chat_toasts\":%s,"
            "\"sfx\":%s,"
            "\"in_game\":%s,\"idle_opacity\":0.45,\"other_idle_opacity\":0.58,\"talk_opacity\":0.95,"
            "\"stream_state\":\"%s\",\"stream_paused\":%s,\"viewer_count\":%u,\"messages\":%s,\"live\":%s,"
            "\"pip_active\":%s,\"pip_enabled\":%s,\"pip_pos\":\"%s\",\"pip_size\":\"%s\",\"pip_zoom\":%d,"
            "\"pip_pan_x\":%d,\"pip_pan_y\":%d,"
            "\"volume\":%d,\"muted\":%s,\"native_available\":%s,\"native_pip\":%s,"
            "\"native_audio\":%s,\"focus_seq\":%u,\"focus_app\":%u,\"game_app\":%u,"
            "\"system_ui\":%s,\"system_ui_known\":%s,\"system_ui_seen\":%s,"
            "\"pad_ps_seq\":%u,\"pad_buttons\":%u,\"pad_menu\":%s}",
            ov_sup ? "true" : "false",
            snap_enabled ? "true" : "false", snap_pos,
            snap_show_self ? "true" : "false", snap_chat ? "true" : "false",
            snap_sfx ? "true" : "false",
            in_game ? "true" : "false",
            state_str(st.state), st.paused ? "true" : "false", st.viewer_count, msgs, live_json,
            stream_pip_is_fresh() ? "true" : "false", snap_pip_enabled ? "true" : "false",
            snap_pip_pos, snap_pip_size, snap_pip_zoom, snap_pip_pan_x, snap_pip_pan_y,
            snap_volume, snap_muted ? "true" : "false",
            stream_native_available() ? "true" : "false",
            stream_pip_native_active() ? "true" : "false",
            stream_native_audio_active() ? "true" : "false",
            stream_gw_controller_focus_seq(), stream_gw_controller_focus_app(),
            stream_gw_game_app_id(),
            sysui == 1 ? "true" : "false",
            sysui >= 0 ? "true" : "false",
            stream_gw_system_ui_seen() ? "true" : "false",
            pad_monitor_ps_seq(), pad_monitor_buttons(),
            pad_monitor_ps_menu_open() ? "true" : "false");
        free(live);
        send_json_snprintf(cfd, 200, resp, sizeof(resp), rlen);
    } else if (strcmp(method, "POST") == 0 && strcmp(path, "/api/reload_shellui") == 0) {
        char msg[256] = "Reload is not available.";
        int ok = 0;
        if (!strcasestr(req, "\r\nX-DNG-Action: reload_shellui")) {
            snprintf(msg, sizeof(msg), "Missing confirmation header.");
        } else if (g_reload_ui_fn) {
            ok = (g_reload_ui_fn(msg, sizeof(msg)) == 0);
        }
        for (char *p = msg; *p; p++) if (*p == '"' || *p == '\\' || (unsigned char)*p < 0x20) *p = ' ';
        char resp[320];
        int rlen = snprintf(resp, sizeof(resp), "{\"ok\":%s,\"message\":\"%s\"}",
                            ok ? "true" : "false", msg);
        send_json_snprintf(cfd, ok ? 200 : 400, resp, sizeof(resp), rlen);
    } else if (strcmp(method, "POST") == 0 && strcmp(path, "/api/logout") == 0) {
        /* The custom header makes browsers preflight cross-site requests, which this
         * server never approves, so another web page can't sign the user out. */
        char msg[256] = "Sign-out is not available.", resp[400];
        int ok = 0;
        if (!strcasestr(req, "\r\nX-DNG-Action: logout")) {
            snprintf(msg, sizeof(msg), "Missing confirmation header.");
        } else if (g_logout_fn) {
            ok = (g_logout_fn(msg, sizeof(msg)) == 0);
        }
        for (char *p = msg; *p; p++) if (*p == '"' || *p == '\\' || (unsigned char)*p < 0x20) *p = ' ';
        int rlen = snprintf(resp, sizeof(resp), "{\"ok\":%s,\"message\":\"%s\"}", ok ? "true" : "false", msg);
        send_json_snprintf(cfd, ok ? 200 : 400, resp, sizeof(resp), rlen);
    } else {
        send_http(cfd, 404, "text/plain", "Not Found", 9);
    }
    close(cfd);
}

struct http_conn_arg {
    int fd;
};

static void *http_conn_thread(void *arg) {
    int fd = ((struct http_conn_arg *)arg)->fd;
    free(arg);
    handle_client(fd);
    atomic_fetch_sub(&g_http_clients, 1);
    return NULL;
}

/* Open the listening socket; -1 on failure (errno set). */
static int http_listen(uint16_t port) {
    int sfd = socket(AF_INET, SOCK_STREAM, 0);
    if (sfd < 0) return -1;
    int one = 1;
    setsockopt(sfd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
#ifdef SO_REUSEPORT
    setsockopt(sfd, SOL_SOCKET, SO_REUSEPORT, &one, sizeof(one));
#endif

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    addr.sin_addr.s_addr = INADDR_ANY;

    int bound = 0;
    for (int attempt = 0; attempt < 15; attempt++) {
        if (bind(sfd, (struct sockaddr *)&addr, sizeof(addr)) == 0) {
            bound = 1;
            break;
        }
        usleep(100000);
    }
    if (!bound || listen(sfd, 8) != 0) {
        int e = errno;
        close(sfd);
        errno = e;
        return -1;
    }
    return sfd;
}

int stream_http_run(uint16_t port, volatile int *stop_flag) {
    int sfd = http_listen(port);
    if (sfd < 0) {
        slog("[http] listen on :%u failed: errno=%d\n", (unsigned)port, errno);
        return -1;
    }
    slog("[http] Go Live Web UI listening on http://0.0.0.0:%u/\n", (unsigned)port);
    quality_load_cfg();
    ov_load_cfg();
    home_stream_load_cfg();
    voice_clips_load_cfg();

    /* The PS5 can abort the listening socket when the network drops, which
     * left the web UI refusing connections until the payload was restarted.
     * Watch for that and open a new listener. */
    int accept_fails = 0;
    int idle_polls = 0;
    while (!(*stop_flag)) {
        struct pollfd pfd = { .fd = sfd, .events = POLLIN, .revents = 0 };
        int pr = poll(&pfd, 1, 500);
        int err = errno;
        int broken = 0;
        if (pr < 0) {
            broken = (err != EINTR);
        } else if (pr > 0 && (pfd.revents & (POLLERR | POLLHUP | POLLNVAL))) {
            broken = 1;
        } else if (pr > 0) {
            idle_polls = 0;
            int cfd = accept(sfd, NULL, NULL);
            err = errno;
            if (cfd >= 0) {
                accept_fails = 0;
                if (atomic_load(&g_http_clients) >= HTTP_MAX_CLIENTS) {
                    close(cfd);
                    continue;
                }
                atomic_fetch_add(&g_http_clients, 1);
                struct http_conn_arg *a = (struct http_conn_arg *)malloc(sizeof(*a));
                if (a) {
                    a->fd = cfd;
                    pthread_t th;
                    if (pthread_create(&th, NULL, http_conn_thread, a) == 0) {
                        pthread_detach(th);
                    } else {
                        free(a);
                        handle_client(cfd);
                        atomic_fetch_sub(&g_http_clients, 1);
                    }
                } else {
                    handle_client(cfd);
                    atomic_fetch_sub(&g_http_clients, 1);
                }
            } else if (err != EINTR && err != EAGAIN && err != EWOULDBLOCK) {
                broken = (++accept_fails >= 5);
            }
        } else if (++idle_polls >= 10) {
            /* Every ~5 s with no traffic, check the socket is still listening. */
            idle_polls = 0;
            int acc = 0;
            socklen_t alen = sizeof(acc);
            if (getsockopt(sfd, SOL_SOCKET, SO_ACCEPTCONN, &acc, &alen) != 0 || !acc) {
                err = errno;
                broken = 1;
            }
        }
        if (!broken) continue;

        slog("[http] listener failed (errno=%d revents=%#x) -> reopening :%u\n",
             err, (unsigned)pfd.revents, (unsigned)port);
        close(sfd);
        while (!(*stop_flag) && (sfd = http_listen(port)) < 0) sleep(1);
        if (sfd < 0) return 0;
        accept_fails = 0;
        idle_polls = 0;
        slog("[http] Go Live Web UI listening again on :%u\n", (unsigned)port);
    }

    close(sfd);
    return 0;
}
