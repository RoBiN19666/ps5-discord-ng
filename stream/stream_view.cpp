extern "C" {
#include "stream_view.h"
#include "stream_gw.h"
#include "stream_ws.h"
#include "stream_rtp.h"
#include "stream_dave.h"
#include "stream_log.h"
#include "stream_native.h"
#include "stream_pip.h"
}

#include "stream_mp4.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <deque>
#include <exception>
#include <new>
#include <string>
#include <vector>

#include <errno.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <pthread.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

using json = nlohmann::json;

#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif

/* ------------------------------------------------------------------------- */
/* Small helpers                                                             */
/* ------------------------------------------------------------------------- */

static uint64_t now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)(ts.tv_nsec / 1000000ULL);
}

static uint32_t get_be32(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static uint16_t get_be16(const uint8_t *p) {
    return (uint16_t)(((uint16_t)p[0] << 8) | p[1]);
}

static std::string json_str(const json &j, const char *k) {
    if (!j.is_object() || !j.contains(k)) return std::string();
    const json &v = j[k];
    return v.is_string() ? v.get<std::string>() : std::string();
}

static std::string key_owner(const char *key) {
    if (!key) return std::string();
    const char *p = strrchr(key, ':');
    return p ? std::string(p + 1) : std::string();
}

static int str_ieq(const char *a, const char *b) {
    if (!a || !b) return 0;
    while (*a && *b) {
        char ca = (char)tolower((unsigned char)*a);
        char cb = (char)tolower((unsigned char)*b);
        if (ca != cb) return 0;
        a++;
        b++;
    }
    return *a == '\0' && *b == '\0';
}

static void send_json(stream_ws_t *ws, const json &j) {
    if (!ws) return;
    try {
        std::string s = j.dump();
        stream_ws_send_text(ws, s.c_str(), s.size());
    } catch (const std::exception &e) {
        slog("[watch] could not serialize a voice message: %s\n", e.what());
    }
}

static void send_dave_bin(stream_ws_t *ws, uint8_t op, const uint8_t *payload, size_t len) {
    if (!ws) return;
    try {
        std::vector<uint8_t> buf(1 + len);
        buf[0] = op;
        if (len && payload) memcpy(buf.data() + 1, payload, len);
        stream_ws_send_binary(ws, buf.data(), buf.size());
    } catch (const std::exception &e) {
        slog("[watch] could not send a binary voice message: %s\n", e.what());
    }
}

static bool send_all(int fd, const void *data, size_t len) {
    const uint8_t *p = (const uint8_t *)data;
    size_t off = 0;
    while (off < len) {
        ssize_t n = send(fd, p + off, len - off, MSG_NOSIGNAL);
        if (n > 0) {
            off += (size_t)n;
            continue;
        }
        if (n < 0 && errno == EINTR) continue;
        return false;
    }
    return true;
}

static bool send_chunk(int fd, const uint8_t *data, size_t len) {
    if (!data || len == 0) return true;
    char hdr[32];
    int n = snprintf(hdr, sizeof(hdr), "%lx\r\n", (unsigned long)len);
    if (n <= 0) return false;
    if (!send_all(fd, hdr, (size_t)n)) return false;
    if (!send_all(fd, data, len)) return false;
    return send_all(fd, "\r\n", 2);
}

static void send_http_error(int fd, int code, const char *text) {
    char hdr[256];
    int n = snprintf(hdr, sizeof(hdr),
        "HTTP/1.1 %d %s\r\n"
        "Content-Type: text/plain; charset=utf-8\r\n"
        "Content-Length: %zu\r\n"
        "X-Content-Type-Options: nosniff\r\n"
        "X-Frame-Options: DENY\r\n"
        "Connection: close\r\n\r\n",
        code, code == 503 ? "Service Unavailable" : "Bad Request",
        strlen(text));
    send_all(fd, hdr, (size_t)n);
    send_all(fd, text, strlen(text));
}

/* ------------------------------------------------------------------------- */
/* Queues between the RTC thread and the /api/watch .m4s HTTP handlers       */
/* ------------------------------------------------------------------------- */

struct MediaFrag {
    uint8_t *data;
    size_t len;
};

struct MediaQueue {
    pthread_mutex_t mtx;
    pthread_cond_t cv;
    std::deque<MediaFrag> q;
    size_t bytes;
    size_t max_bytes;
    int closed;

    MediaQueue() : bytes(0), max_bytes(8u * 1024u * 1024u), closed(0) {
        pthread_mutex_init(&mtx, NULL);
        pthread_cond_init(&cv, NULL);
    }
    ~MediaQueue() {
        clear_locked();
        pthread_mutex_destroy(&mtx);
        pthread_cond_destroy(&cv);
    }

    void clear_locked() {
        for (MediaFrag &f : q) free(f.data);
        q.clear();
        bytes = 0;
    }
    void reset() {
        pthread_mutex_lock(&mtx);
        clear_locked();
        closed = 0;
        pthread_mutex_unlock(&mtx);
    }
    void close() {
        pthread_mutex_lock(&mtx);
        closed = 1;
        pthread_cond_broadcast(&cv);
        pthread_mutex_unlock(&mtx);
    }
    void push(uint8_t *data, size_t len) {
        if (!data || len == 0) {
            free(data);
            return;
        }
        pthread_mutex_lock(&mtx);
        if (closed || len > max_bytes) {
            pthread_mutex_unlock(&mtx);
            free(data);
            return;
        }
        while (!q.empty() && bytes + len > max_bytes) {
            MediaFrag f = q.front();
            q.pop_front();
            bytes -= f.len;
            free(f.data);
        }
        try {
            q.push_back(MediaFrag{data, len});
        } catch (...) {
            pthread_mutex_unlock(&mtx);
            free(data);
            return;
        }
        bytes += len;
        pthread_cond_broadcast(&cv);
        pthread_mutex_unlock(&mtx);
    }
    /* Caller owns the returned buffer.  Returns 0 when the queue is closed
     * and empty, otherwise 1. */
    int pop(uint8_t **data, size_t *len) {
        pthread_mutex_lock(&mtx);
        while (q.empty() && !closed) pthread_cond_wait(&cv, &mtx);
        if (q.empty()) {
            pthread_mutex_unlock(&mtx);
            *data = NULL;
            *len = 0;
            return 0;
        }
        MediaFrag f = q.front();
        q.pop_front();
        bytes -= f.len;
        pthread_mutex_unlock(&mtx);
        *data = f.data;
        *len = f.len;
        return 1;
    }
};

/* ------------------------------------------------------------------------- */
/* Watch session state                                                       */
/* ------------------------------------------------------------------------- */

enum {
    SV_IDLE = 0,
    SV_WAIT = 1,      /* waiting for Discord's STREAM_CREATE + SERVER_UPDATE */
    SV_CONNECT = 2,
    SV_LIVE = 3,
    SV_ERROR = 4,
};

struct WatchSession {
    pthread_mutex_t mtx;
    pthread_cond_t idle_cv;
    int starting;
    int running;
    int state;
    std::atomic<int> stop_flag;
    char error[256];
    char key[160];
    char name[128];
    char codec[32];
    uint32_t width;
    uint32_t height;
    int info_ready;
    uint64_t info_ready_ms;
    int audio_ready;
    int clients_started;
    int clients_active;
    int native_audio;
    int native_client;
    int video_client;
    int audio_client;
    uint64_t clients_zero_ms;
    uint32_t sid;
    uint32_t next_sid;
    MediaQueue vq;
    MediaQueue aq;
    std::vector<uint8_t> vinit;
    std::vector<uint8_t> ainit;

    WatchSession()
        : starting(0), running(0), state(SV_IDLE), width(0), height(0),
          info_ready(0), info_ready_ms(0), audio_ready(0),
          clients_started(0), clients_active(0),
          native_audio(0), native_client(0),
          video_client(0), audio_client(0), clients_zero_ms(0),
          sid(0), next_sid(1) {
        pthread_mutex_init(&mtx, NULL);
        pthread_cond_init(&idle_cv, NULL);
        error[0] = '\0';
        key[0] = '\0';
        name[0] = '\0';
        codec[0] = '\0';
        vq.max_bytes = 32u * 1024u * 1024u;
        aq.max_bytes = 4u * 1024u * 1024u;
    }
};

static WatchSession g_sv;
/* Serialises start requests. Without this, two callers can both pass the
 * running/starting check, then one resets the session while the other is
 * still negotiating with the gateway. A later start intentionally replaces
 * an active watch, but that replacement must be decided under one lock. */
static pthread_mutex_t g_start_mtx = PTHREAD_MUTEX_INITIALIZER;

static void sv_set_error(const char *msg) {
    pthread_mutex_lock(&g_sv.mtx);
    snprintf(g_sv.error, sizeof(g_sv.error), "%s", msg ? msg : "watch failed");
    g_sv.state = SV_ERROR;
    pthread_mutex_unlock(&g_sv.mtx);
}

static void sv_set_state(int state) {
    pthread_mutex_lock(&g_sv.mtx);
    g_sv.state = state;
    pthread_mutex_unlock(&g_sv.mtx);
}

static int key_is_valid(const char *key) {
    size_t n = strlen(key);
    /* Match stream_gw_watch_begin(): its fixed bridge/cave slots hold at
     * most 127 bytes plus NUL. */
    if (n == 0 || n >= 128) return 0;
    if (strncmp(key, "guild:", 6) != 0 && strncmp(key, "call:", 5) != 0) return 0;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)key[i];
        if (c < 0x20 || c >= 0x7f) return 0;
    }
    return 1;
}

/* ------------------------------------------------------------------------- */
/* H.264 RTP depacketizer / frame assembler                                  */
/* ------------------------------------------------------------------------- */

struct VideoRx {
    static constexpr size_t kMaxNal = 4u * 1024u * 1024u;
    static constexpr size_t kMaxAccessUnit = 16u * 1024u * 1024u;
    static constexpr unsigned kMaxNalsPerFrame = 512;
    static constexpr uint64_t kFrameTimeoutMs = 1500;

    int have_seq;
    uint16_t next_seq;
    int broken;
    int need_keyframe;
    uint64_t last_pkt_ms;
    uint64_t last_frame_ms;
    uint64_t last_pli_ms;
    std::vector<uint8_t> frame;
    std::vector<uint8_t> nalu;
    int fu_active;
    int frame_has_idr;
    unsigned frame_nals;
    uint64_t frame_start_ms;
    uint32_t frame_ts;
    int frame_has_ts;
    std::vector<uint8_t> sps;
    std::vector<uint8_t> pps;
    int have_base;
    uint32_t base_ts;
    int have_last_ts;
    uint32_t last_ts;
    uint32_t last_dur;
    int video_ssrc_known;
    int frame_ready;
    uint32_t stat_pkts, stat_frames, stat_seq_gap, stat_reorder, stat_ts_gap, stat_idr_frames;

    VideoRx() : have_seq(0), next_seq(0), broken(1), need_keyframe(1),
                last_pkt_ms(0), last_frame_ms(0), last_pli_ms(0), fu_active(0), frame_has_idr(0),
                frame_nals(0), frame_start_ms(0),
                frame_ts(0), frame_has_ts(0), have_base(0), base_ts(0),
                have_last_ts(0), last_ts(0), last_dur(3000),
                video_ssrc_known(0), frame_ready(0), stat_pkts(0), stat_frames(0),
                stat_seq_gap(0), stat_reorder(0), stat_ts_gap(0), stat_idr_frames(0) {}

    void reset_frame() {
        frame.clear();
        nalu.clear();
        fu_active = 0;
        frame_has_idr = 0;
        frame_has_ts = 0;
        frame_ready = 0;
        frame_nals = 0;
        frame_start_ms = 0;
    }

    bool add_nal(const uint8_t *nal, size_t len) {
        if (!nal || len == 0) return true;
        if (++frame_nals > kMaxNalsPerFrame) {
            broken = 1;
            need_keyframe = 1;
            reset_frame();
            return false;
        }
        if (len > kMaxNal || frame.size() + 4u + len > kMaxAccessUnit) {
            broken = 1;
            need_keyframe = 1;
            reset_frame();
            return false;
        }
        uint8_t type = nal[0] & 0x1f;
        static const uint8_t sc[4] = {0, 0, 0, 1};
        try {
            frame.insert(frame.end(), sc, sc + 4);
            frame.insert(frame.end(), nal, nal + len);
        } catch (const std::bad_alloc &) {
            broken = 1;
            need_keyframe = 1;
            reset_frame();
            return false;
        }
        if (type == 5) frame_has_idr = 1;
        if (type == 7) {
            try { sps.assign(nal, nal + len); }
            catch (const std::bad_alloc &) { sps.clear(); }
        }
        if (type == 8) {
            try { pps.assign(nal, nal + len); }
            catch (const std::bad_alloc &) { pps.clear(); }
        }
        return true;
    }

    /* Feed one RTP payload. Returns true when an access unit is complete. */
    int feed(const uint8_t *p, size_t len, uint16_t seq, uint32_t ts, int marker,
             const uint8_t *&out_frame, size_t &out_len, uint32_t &out_ts,
             int &out_idr) {
        out_frame = NULL;
        out_len = 0;
        out_ts = 0;
        out_idr = 0;
        if (!p || len == 0) return 0;
        stat_pkts++;
        if (frame_ready) reset_frame();

        if (have_seq) {
            int16_t delta = (int16_t)(seq - next_seq);
            if (delta < 0) { stat_reorder++; return 0; } /* duplicate or reordered past our window */
            if (delta > 0) {
                stat_seq_gap++;
                broken = 1;
                need_keyframe = 1;
                reset_frame();
                next_seq = seq;
            }
        } else {
            have_seq = 1;
            next_seq = seq;
        }
        next_seq = (uint16_t)(seq + 1);

        if (frame_has_ts && ts != frame_ts) {
            /* A previous access unit never got its marker packet. */
            stat_ts_gap++;
            broken = 1;
            need_keyframe = 1;
            reset_frame();
        }
        last_pkt_ms = now_ms();
        if (!frame_has_ts) {
            frame_ts = ts;
            frame_has_ts = 1;
            frame_start_ms = last_pkt_ms;
        }
        if (frame_start_ms && last_pkt_ms - frame_start_ms > kFrameTimeoutMs) {
            broken = 1;
            need_keyframe = 1;
            reset_frame();
            return 0;
        }

        uint8_t type = p[0] & 0x1f;
        if (type >= 1 && type <= 23) {
            if (!add_nal(p, len)) return 0;
        } else if (type == 24) { /* STAP-A */
            size_t off = 1;
            while (off + 2 <= len) {
                size_t n = get_be16(p + off);
                off += 2;
                if (n == 0 || off + n > len) break;
                if (!add_nal(p + off, n)) return 0;
                off += n;
            }
        } else if (type == 28) { /* FU-A */
            if (len < 2) return 0;
            uint8_t fu = p[1];
            int start = (fu & 0x80) != 0;
            int end = (fu & 0x40) != 0;
            if (start) {
                nalu.clear();
                try {
                    nalu.push_back((uint8_t)((p[0] & 0xe0) | (fu & 0x1f)));
                } catch (const std::bad_alloc &) {
                    broken = 1;
                    need_keyframe = 1;
                    reset_frame();
                    return 0;
                }
                fu_active = 1;
            }
            if (!fu_active) return 0;
            if (len > 2) {
                if (nalu.size() + (len - 2) > kMaxNal) {
                    broken = 1;
                    need_keyframe = 1;
                    reset_frame();
                    return 0;
                }
                try {
                    nalu.insert(nalu.end(), p + 2, p + len);
                } catch (const std::bad_alloc &) {
                    broken = 1;
                    need_keyframe = 1;
                    reset_frame();
                    return 0;
                }
            }
            if (end) {
                bool ok = add_nal(nalu.data(), nalu.size());
                if (!ok) return 0;
                nalu.clear();
                fu_active = 0;
            }
        } else {
            /* Unsupported NAL types are ignored; the frame will fail to be a
             * keyframe and we ask for a new one. */
        }

        if (marker) {
            if (frame.empty()) return 0;
            out_frame = frame.data();
            out_len = frame.size();
            out_ts = frame_ts;
            out_idr = frame_has_idr;
            frame_ready = 1;
            last_frame_ms = now_ms();
            stat_frames++;
            if (frame_has_idr) stat_idr_frames++;
            return 1;
        }
        return 0;
    }
};

/* ------------------------------------------------------------------------- */
/* Session thread                                                            */
/* ------------------------------------------------------------------------- */

static void watch_thread_main(void) {
    WatchSession *sv = &g_sv;
    char key[160] = {0}, self_uid[32] = {0}, streamer_id[32] = {0};
    stream_watch_creds_t creds;
    memset(&creds, 0, sizeof(creds));

    pthread_mutex_lock(&sv->mtx);
    snprintf(key, sizeof(key), "%s", sv->key);
    int native_audio = sv->native_audio;
    pthread_mutex_unlock(&sv->mtx);
    snprintf(streamer_id, sizeof(streamer_id), "%s", key_owner(key).c_str());
    int native_rc = stream_native_begin(native_audio);
    pthread_mutex_lock(&sv->mtx);
    sv->native_client = (native_audio && native_rc) ? 1 : 0;
    pthread_mutex_unlock(&sv->mtx);

    int failed = 0;
    char errmsg[200] = {0};
    stream_ws_t *ws = NULL;
    stream_dave_t *dave = NULL;
    stream_rtp_t *rtp = NULL;
    uint64_t dave_group = 0;
    uint16_t dave_version = 0;
    uint32_t our_ssrc = 0, video_ssrc = 0, audio_ssrc = 0, rtx_ssrc = 0;
    VideoRx vrx;
    uint32_t video_frag_seq = 1, audio_frag_seq = 1;
    VideoRx *v = &vrx;
    std::vector<uint8_t> decbuf;
    std::vector<uint8_t> audio_dec;
    int media_started = 0;
    int have_audio_base = 0;
    uint32_t audio_base_ts = 0;
    uint32_t rx_audio = 0, rx_video = 0, dave_audio_fail = 0, dave_video_fail = 0;
    uint32_t rx_rtx = 0, v_broken_drop = 0;
    uint32_t rtp_recv_err = 0;
    uint64_t last_rtp_stats = 0;
    uint64_t last_session_check = 0;
    uint64_t last_watch_check = 0;
    std::string endpoint, host, authority, path = "/";
    uint16_t port = 443;
    size_t slash = std::string::npos;
    size_t colon = std::string::npos;
    int transport_mode = STREAM_RTP_MODE_AES256_GCM_RTPSIZE;
    const char *transport_mode_name = "aead_aes256_gcm_rtpsize";
    uint64_t hb_interval = 0;
    uint64_t last_hb = 0;
    int64_t seq_ack = -1;
    uint64_t live_since = 0;
    uint64_t connect_deadline = 0;
    uint64_t rtp_rate_ms = 0;
    unsigned rtp_rate_pkts = 0;

    /* Wait for Discord's STREAM_CREATE + STREAM_SERVER_UPDATE reply. */
    {
        uint64_t deadline = now_ms() + 20000;
        for (;;) {
            if (sv->stop_flag.load()) { failed = 0; errmsg[0] = '\0'; goto done; }
            int st = stream_gw_watch_get(&creds);
            if (st == 2) break;
            if (st == 4) {
                failed = 1;
                snprintf(errmsg, sizeof(errmsg), "%s",
                         creds.error[0] ? creds.error : "Could not start watching");
                break;
            }
            if (st == 3) {
                failed = 1;
                snprintf(errmsg, sizeof(errmsg), "%s",
                         creds.error[0] ? creds.error : "Stream ended");
                break;
            }
            if (st == 0) { failed = 1; snprintf(errmsg, sizeof(errmsg), "Watch request was cancelled"); break; }
            if (now_ms() >= deadline) {
                failed = 1;
                snprintf(errmsg, sizeof(errmsg), "Discord did not answer the watch request");
                break;
            }
            usleep(50000);
        }
    }
    if (failed) goto done;

    snprintf(self_uid, sizeof(self_uid), "%s", creds.self_user_id);
    if (streamer_id[0] == '\0') {
        snprintf(streamer_id, sizeof(streamer_id), "%s", creds.streamer_id);
    }
    /* For Go Live the server's DAVE group is the stream's RTC server ID
     * minus one.  (The voice channel ID is NOT the stream's DAVE group: using
     * it makes the stream server reject every Welcome with "Unexpected group
     * ID in Welcome".) */
    dave_group = strtoull(creds.rtc_server_id, NULL, 10);
    if (dave_group > 0) dave_group -= 1;
    else dave_group = strtoull(creds.rtc_channel_id, NULL, 10);
    slog("[watch] DAVE group=%llu\n", (unsigned long long)dave_group);

    /* Endpoint is host[:port][/path]; append the voice gateway version. */
    endpoint = creds.endpoint;
    host = endpoint;
    path = "/";
    slash = host.find('/');
    authority = host.substr(0, slash);
    if (slash != std::string::npos) path = host.substr(slash);
    colon = authority.rfind(':');
    if (colon != std::string::npos) {
        port = (uint16_t)atoi(authority.c_str() + colon + 1);
        host = authority.substr(0, colon);
    } else host = authority;
    if (path.empty() || path.back() != '/') path += '/';
    path += "?v=8";

    sv_set_state(SV_CONNECT);
    slog("[watch] connecting to wss://%s:%u%s (key=%s)\n",
         host.c_str(), (unsigned)port, path.c_str(), key);
    ws = stream_ws_connect(host.c_str(), port, path.c_str());
    if (!ws) {
        failed = 1;
        snprintf(errmsg, sizeof(errmsg), "Could not reach the stream voice server");
        goto done;
    }
    dave = stream_dave_create();
    if (!dave) {
        failed = 1;
        snprintf(errmsg, sizeof(errmsg), "Could not initialize DAVE");
        goto done;
    }
    if (streamer_id[0]) stream_dave_add_user(dave, streamer_id);

    /* Identify as a decode-only screen viewer. */
    send_json(ws, {
        {"op", 0},
        {"d", {
            {"server_id", std::string(creds.rtc_server_id)},
            {"user_id", std::string(self_uid)},
            {"session_id", std::string(creds.session_id)},
            {"token", std::string(creds.token)},
            {"video", true},
            /* Real clients identify a stream connection as a screen sender.
             * They then announce an empty, zero-SSRC outbound video state
             * (opcode 12) right after Session Description; that is what tells
             * Discord this connection is receive-only. */
            {"streams", json::array({
                {{"type", "screen"}, {"rid", "100"}, {"quality", 100}}
            })},
            {"max_dave_protocol_version", 1}
        }}
    });

    last_hb = now_ms();
    connect_deadline = now_ms() + 20000;
    rtp_rate_ms = now_ms();
    rtp_rate_pkts = 0;

    while (!sv->stop_flag.load()) {
        uint64_t t = now_ms();

        /* A connected stream voice socket must answer SESSION_DESCRIPTION;
         * otherwise the browser would spin forever waiting for "ready". */
        if (!live_since && connect_deadline && t >= connect_deadline) {
            failed = 1;
            snprintf(errmsg, sizeof(errmsg),
                     "Stream voice server did not answer SESSION_DESCRIPTION");
            break;
        }

        /* Heartbeat. */
        if (hb_interval > 0 && t - last_hb >= hb_interval) {
            send_json(ws, {{"op", 3}, {"d", {{"t", (uint64_t)time(NULL) * 1000ULL}, {"seq_ack", seq_ack}}}});
            last_hb = t;
        }

        /* Drain the UDP socket. */
        for (int i = 0; i < 128; i++) {
            uint8_t plain[2048];
            size_t plen = 0;
            int is_rtcp = 0;
            int got = stream_rtp_recv_plain(rtp, plain, sizeof(plain), &plen, &is_rtcp);
            if (got < 0) { rtp_recv_err++; break; }
            if (got == 0) break;
            if (is_rtcp) continue;
            if (plen < 12 || (plain[0] >> 6) != 2) continue;
            if (t - rtp_rate_ms >= 1000) {
                rtp_rate_ms = t;
                rtp_rate_pkts = 0;
            }
            if (++rtp_rate_pkts > 8000) {
                if (rtp_rate_pkts == 8001)
                    slog("[watch] RTP rate limit exceeded; dropping excess packets\n");
                continue;
            }

            size_t hdr = 12 + (size_t)(plain[0] & 0x0f) * 4;
            if (hdr > plen) continue;
            if (plain[0] & 0x10) {
                if (hdr + 4 > plen) continue;
                size_t words = get_be16(plain + hdr + 2);
                hdr += 4 + words * 4;
                if (hdr > plen) continue;
            }
            if (plain[0] & 0x20) {
                uint8_t pad = plain[plen - 1];
                if (pad == 0 || pad > plen - hdr) continue;
                plen -= pad;
            }
            if (hdr >= plen) continue;

            int marker = (plain[1] & 0x80) != 0;
            uint8_t pt = plain[1] & 0x7f;
            uint16_t seq = get_be16(plain + 2);
            uint32_t ts = get_be32(plain + 4);
            uint32_t ssrc = get_be32(plain + 8);
            const uint8_t *payload = plain + hdr;
            size_t payload_len = plen - hdr;

            int is_audio = (pt == 120) || (audio_ssrc && ssrc == audio_ssrc);
            if (is_audio) { /* Opus */
                if (audio_ssrc && ssrc != audio_ssrc) continue;
                if (!audio_ssrc) audio_ssrc = ssrc;
                rx_audio++;
                if (media_started) {
                    try {
                        audio_dec.resize(payload_len + 256);
                    } catch (const std::bad_alloc &) {
                        slog("[watch] out of memory preparing an audio packet\n");
                        continue;
                    }
                    size_t out_len = 0;
                    if (stream_dave_decrypt(dave, 0, payload, payload_len,
                                            audio_dec.data(), audio_dec.size(), &out_len) == 0 &&
                        out_len > 0) {
                        stream_native_audio_feed(audio_dec.data(), out_len);
                        if (!have_audio_base) {
                            audio_base_ts = ts;
                            have_audio_base = 1;
                        }
                        uint32_t dts = ts - audio_base_ts;
                        uint8_t *frag = NULL;
                        size_t frag_len = 0;
                        if (stream_mp4_audio_fragment(audio_dec.data(), out_len, dts, 960,
                                                      audio_frag_seq++, &frag, &frag_len) == 0) {
                            if (!sv->audio_ready) {
                                pthread_mutex_lock(&sv->mtx);
                                sv->audio_ready = 1;
                                pthread_mutex_unlock(&sv->mtx);
                            }
                            sv->aq.push(frag, frag_len);
                        }
                    } else if (media_started) dave_audio_fail++;
                }
                continue;
            }

            if (!video_ssrc && pt != 103) continue; /* only H.264 video until OP 12 names it */
            if (rtx_ssrc && ssrc == rtx_ssrc) { rx_rtx++; continue; }
            if (video_ssrc && ssrc != video_ssrc) continue;
            if (!video_ssrc) {
                video_ssrc = ssrc;
                v->video_ssrc_known = 1;
            }
            rx_video++;

            const uint8_t *frm = NULL;
            size_t frm_len = 0;
            uint32_t frm_ts = 0;
            int frm_idr = 0;
            if (!v->feed(payload, payload_len, seq, ts, marker, frm, frm_len, frm_ts, frm_idr))
                continue;
            if (!frm || frm_len == 0) continue;

            if (v->broken && !frm_idr) {
                v_broken_drop++;
                v->need_keyframe = 1;
                continue;
            }
            if (frm_idr && (v->sps.empty() || v->pps.empty())) {
                /* Usually SPS/PPS precede the IDR in the same access unit; if
                 * they do not, the next keyframe will carry them. */
                v->need_keyframe = 1;
                continue;
            }

            /* Build the init segment once, as soon as the first keyframe's
             * SPS/PPS are available. */
            pthread_mutex_lock(&sv->mtx);
            int need_init = (!sv->info_ready && frm_idr &&
                             !v->sps.empty() && !v->pps.empty());
            pthread_mutex_unlock(&sv->mtx);
            if (need_init) {
                uint8_t profile = v->sps.size() > 1 ? v->sps[1] : 0;
                uint8_t compat = v->sps.size() > 2 ? v->sps[2] : 0;
                uint8_t level = v->sps.size() > 3 ? v->sps[3] : 0;
                uint32_t w = 0, h = 0;
                stream_mp4_parse_sps(v->sps.data(), v->sps.size(),
                                     &profile, &compat, &level, &w, &h);
                if (!w || !h) { w = 1920; h = 1080; }
                uint8_t *vi = NULL;
                size_t vlen = 0;
                uint8_t *ai = NULL;
                size_t alen = 0;
                int vok = stream_mp4_video_init(v->sps.data(), v->sps.size(),
                                                 v->pps.data(), v->pps.size(),
                                                 w, h, &vi, &vlen);
                int aok = stream_mp4_audio_init(48000, 2, &ai, &alen);
                if (vok == 0 && aok == 0) {
                    int init_ok = 1;
                    pthread_mutex_lock(&sv->mtx);
                    if (!sv->info_ready) {
                        try {
                            sv->vinit.assign(vi, vi + vlen);
                            sv->ainit.assign(ai, ai + alen);
                        } catch (const std::bad_alloc &) {
                            sv->vinit.clear();
                            sv->ainit.clear();
                            init_ok = 0;
                        }
                        if (init_ok) {
                            snprintf(sv->codec, sizeof(sv->codec), "avc1.%02X%02X%02X",
                                     profile, compat, level);
                            sv->width = w;
                            sv->height = h;
                            sv->info_ready = 1;
                            sv->info_ready_ms = t;
                        }
                    }
                    pthread_mutex_unlock(&sv->mtx);
                }
                free(vi);
                free(ai);
            }

            pthread_mutex_lock(&sv->mtx);
            int info_ok = sv->info_ready ? 1 : 0;
            pthread_mutex_unlock(&sv->mtx);
            if (!info_ok) {
                v->need_keyframe = 1;
                continue;
            }

            try {
                decbuf.resize(frm_len + 4096);
            } catch (const std::bad_alloc &) {
                v->broken = 1;
                v->need_keyframe = 1;
                slog("[watch] out of memory preparing a %zu byte access unit\n", frm_len);
                continue;
            }
            size_t dec_len = 0;
            if (stream_dave_decrypt(dave, 1, frm, frm_len,
                                    decbuf.data(), decbuf.size(), &dec_len) != 0 ||
                dec_len == 0) {
                dave_video_fail++;
                v->broken = 1;
                v->need_keyframe = 1;
                continue;
            }

            if (!media_started) {
                if (!frm_idr) continue;
                media_started = 1;
                v->base_ts = frm_ts;
                v->have_base = 1;
            }
            if (!v->have_base) {
                v->base_ts = frm_ts;
                v->have_base = 1;
            }

            uint32_t dur = v->have_last_ts ? (frm_ts - v->last_ts) : v->last_dur;
            if (dur == 0) dur = v->last_dur;
            if (dur < 300) dur = 300;
            if (dur > 30000) dur = 30000;
            v->last_dur = dur;
            v->last_ts = frm_ts;
            v->have_last_ts = 1;

            uint32_t dts = frm_ts - v->base_ts;
            uint8_t *frag = NULL;
            size_t frag_len = 0;
            if (stream_mp4_video_fragment(decbuf.data(), dec_len, dts, dur,
                                          frm_idr, video_frag_seq++, &frag, &frag_len) == 0)
                sv->vq.push(frag, frag_len);

            pthread_mutex_lock(&sv->mtx);
            uint32_t nw = sv->width, nh = sv->height;
            pthread_mutex_unlock(&sv->mtx);
            stream_native_video_feed(decbuf.data(), dec_len,
                                     v->sps.data(), v->sps.size(),
                                     v->pps.data(), v->pps.size(),
                                     dts, frm_idr, (int)nw, (int)nh);

            if (frm_idr) {
                v->broken = 0;
                v->need_keyframe = 0;
            }
        }

        /* Ask for a keyframe while we have no decodable picture. */
        if (v->video_ssrc_known && (v->need_keyframe || stream_native_needs_keyframe()) && video_ssrc &&
            t - v->last_pli_ms >= 500) {
            v->last_pli_ms = t;
            uint8_t pli[12];
            pli[0] = 0x81;
            pli[1] = 206;
            pli[2] = 0;
            pli[3] = 2;
            uint8_t *p4 = pli + 4;
            p4[0] = (uint8_t)(our_ssrc >> 24); p4[1] = (uint8_t)(our_ssrc >> 16);
            p4[2] = (uint8_t)(our_ssrc >> 8);  p4[3] = (uint8_t)our_ssrc;
            uint8_t *p8 = pli + 8;
            p8[0] = (uint8_t)(video_ssrc >> 24); p8[1] = (uint8_t)(video_ssrc >> 16);
            p8[2] = (uint8_t)(video_ssrc >> 8);  p8[3] = (uint8_t)video_ssrc;
            stream_rtp_send_rtcp_plain(rtp, pli, sizeof(pli));
        }

        if (video_ssrc && last_rtp_stats == 0) last_rtp_stats = t;
        if (video_ssrc && t - last_rtp_stats >= 5000) {
            last_rtp_stats = t;
            slog("[watch] rtp stats: vpkts=%u vframes=%u vgap=%u vreorder=%u vtsgap=%u "
                 "vidr=%u vdrop=%u vdave_fail=%u vrtx=%u apkts=%u rtp_err=%u broken=%d key=%d\n",
                 v->stat_pkts, v->stat_frames, v->stat_seq_gap, v->stat_reorder,
                 v->stat_ts_gap, v->stat_idr_frames, v_broken_drop, dave_video_fail,
                 rx_rtx, rx_audio, rtp_recv_err, v->broken, v->need_keyframe);
        }

        /* A friend can stop Go Live while the RTC voice session stays open.
         * In that case the SFU can simply stop sending video and a STREAM_DELETE
         * may never reach the main gateway.  Do not leave a black PiP and an
         * active watch behind: close the watch after 5 s without video packets
         * (and also after 5 s without a complete access unit). */
        /* last_pkt_ms/last_frame_ms can be updated while draining RTP after
         * the loop timestamp t was captured.  Compare against a fresh clock
         * and guard the subtraction: unsigned wrap would otherwise look like
         * an arbitrarily long gap and close a healthy watch immediately. */
        uint64_t now_video = now_ms();
        if (live_since && v->last_pkt_ms && now_video > v->last_pkt_ms &&
            now_video - v->last_pkt_ms >= 5000) {
            failed = 1;
            snprintf(errmsg, sizeof(errmsg), "Stream video stopped");
            break;
        }
        if (live_since && v->last_frame_ms && now_video > v->last_frame_ms &&
            now_video - v->last_frame_ms >= 5000) {
            failed = 1;
            snprintf(errmsg, sizeof(errmsg), "Stream video stopped");
            break;
        }

        /* Watchdog for an abandoned browser page. */
        if (t - last_session_check >= 200) {
            last_session_check = t;
            int stop_now = 0;
            int no_keyframe = 0;
            pthread_mutex_lock(&sv->mtx);
            if (sv->clients_started && sv->clients_active == 0 && !sv->native_client &&
                sv->clients_zero_ms && t - sv->clients_zero_ms >= 4000)
                stop_now = 1;
            if (!sv->clients_started && sv->info_ready && !sv->native_client && sv->info_ready_ms &&
                t - sv->info_ready_ms >= 30000)
                stop_now = 1;
            if (!sv->info_ready && live_since && t - live_since >= 20000)
                no_keyframe = 1;
            pthread_mutex_unlock(&sv->mtx);
            if (no_keyframe) {
                failed = 1;
                snprintf(errmsg, sizeof(errmsg),
                         "No video keyframe received (vpkts=%u apkts=%u rtp_err=%u dave_v_fail=%u dave_a_fail=%u)",
                         rx_video, rx_audio, rtp_recv_err, dave_video_fail, dave_audio_fail);
                break;
            }
            if (stop_now) {
                failed = 0;
                snprintf(errmsg, sizeof(errmsg), "Browser disconnected");
                break;
            }
        }

        /* The main gateway tracks the streamer's voice state and Discord's
         * STREAM_DELETE.  Notice promptly when the watch is no longer valid. */
        if (t - last_watch_check >= 500) {
            last_watch_check = t;
            stream_watch_creds_t wc;
            memset(&wc, 0, sizeof(wc));
            int wst = stream_gw_watch_get(&wc);
            if (wst == 3) {
                failed = 1;
                snprintf(errmsg, sizeof(errmsg), "%s",
                         wc.error[0] ? wc.error : "Stream ended");
                break;
            }
            if (wst == 4) {
                failed = 1;
                snprintf(errmsg, sizeof(errmsg), "%s",
                         wc.error[0] ? wc.error : "Watch failed");
                break;
            }
            if (wst == 0) {
                failed = 0;
                snprintf(errmsg, sizeof(errmsg), "Watch stopped");
                break;
            }
        }

        /* Voice gateway messages; use a short timeout so the UDP loop runs
         * often enough. */
        uint8_t op_ws = 0;
        uint8_t *buf = NULL;
        size_t len = 0;
        uint16_t close_code = 0;
        int rr = stream_ws_recv(ws, 10, &op_ws, &buf, &len, &close_code);
        if (rr < 0) {
            failed = 1;
            snprintf(errmsg, sizeof(errmsg), "Stream voice connection closed");
            break;
        }
        if (rr == 0) continue;

        if (op_ws == WS_OP_BINARY && len >= 3) {
            try {
            uint16_t seq = (uint16_t)(((uint16_t)buf[0] << 8) | buf[1]);
            uint8_t vop = buf[2];
            const uint8_t *payload = buf + 3;
            size_t plen = len - 3;
            seq_ack = (int64_t)seq;

            if (vop == 25) {
                stream_dave_on_external_sender(dave, payload, plen);
            } else if (vop == 27) {
                uint8_t *cw = NULL;
                size_t cw_len = 0;
                stream_dave_on_proposals(dave, payload, plen, &cw, &cw_len);
                if (cw && cw_len > 0) {
                    send_dave_bin(ws, 28, cw, cw_len);
                    free(cw);
                }
            } else if (vop == 29 || vop == 30) {
                uint16_t tid = 0;
                int send_ready = 0, invalid = 0;
                if (vop == 29) stream_dave_on_commit(dave, payload, plen, &tid, &send_ready, &invalid);
                else           stream_dave_on_welcome(dave, payload, plen, &tid, &send_ready, &invalid);
                if (invalid) {
                    send_json(ws, {{"op", 31}, {"d", {{"transition_id", tid}}}});
                    uint8_t *kp = NULL;
                    size_t kp_len = 0;
                    stream_dave_init(dave, 1, dave_group, self_uid, 0, 0, &kp, &kp_len);
                    if (kp && kp_len > 0) { send_dave_bin(ws, 26, kp, kp_len); free(kp); }
                    stream_dave_set_remote_user(dave, streamer_id);
                } else if (send_ready) {
                    send_json(ws, {{"op", 23}, {"d", {{"transition_id", tid}}}});
                }
            }
            } catch (const std::exception &e) {
                /* A malformed DAVE transition or allocation failure must not
                 * take down the payload; drop this message and let the watch
                 * session continue (it will fail on the next bad frame). */
                slog("[watch] ignored DAVE binary message after exception: %s\n", e.what());
            }
        } else if (op_ws == WS_OP_TEXT) {
            try {
            json msg = json::parse((const char *)buf, (const char *)buf + len, nullptr, false);
            if (!msg.is_discarded() && msg.contains("op")) {
                int vop = msg["op"].get<int>();
                if (msg.contains("seq") && msg["seq"].is_number_integer())
                    seq_ack = msg["seq"].get<int64_t>();
                const json &d = msg.contains("d") ? msg["d"] : json::object();

                if (vop == 8) {
                    if (d.contains("heartbeat_interval") && d["heartbeat_interval"].is_number())
                        hb_interval = (uint64_t)d["heartbeat_interval"].get<double>();
                    slog("[watch] voice HELLO hb=%llu ms\n", (unsigned long long)hb_interval);
                } else if (vop == 2) { /* READY */
                    std::string sfu_ip = json_str(d, "ip");
                    uint16_t sfu_port = (uint16_t)d.value("port", 0);
                    our_ssrc = d.value("ssrc", 0u);
                    if (d.contains("modes") && d["modes"].is_array()) {
                        bool have_aes = false, have_xchacha = false;
                        for (const auto &m : d["modes"]) {
                            if (!m.is_string()) continue;
                            if (m.get<std::string>() == "aead_aes256_gcm_rtpsize")
                                have_aes = true;
                            else if (m.get<std::string>() == "aead_xchacha20_poly1305_rtpsize")
                                have_xchacha = true;
                        }
                        if (have_aes) {
                            transport_mode = STREAM_RTP_MODE_AES256_GCM_RTPSIZE;
                            transport_mode_name = "aead_aes256_gcm_rtpsize";
                        } else if (have_xchacha) {
                            transport_mode = STREAM_RTP_MODE_XCHACHA20_POLY1305_RTPSIZE;
                            transport_mode_name = "aead_xchacha20_poly1305_rtpsize";
                        } else {
                            failed = 1;
                            snprintf(errmsg, sizeof(errmsg),
                                     "Stream server offered no supported transport encryption mode");
                            free(buf);
                            buf = NULL;
                            break;
                        }
                    }
                    slog("[watch] voice READY sfu=%s:%u ssrc=%u\n",
                         sfu_ip.c_str(), (unsigned)sfu_port, our_ssrc);
                    rtp = NULL;
                    char my_ip[64] = {0};
                    uint16_t my_port = 0;
                    int transport_ok = 0;
                    for (int attempt = 0; attempt < 2; attempt++) {
                        rtp = stream_rtp_open(sfu_ip.c_str(), sfu_port, 0, our_ssrc, 0);
                        if (!rtp) {
                            slog("[watch] UDP socket open failed (attempt %d)\n", attempt + 1);
                            continue;
                        }
                        if (stream_rtp_ip_discovery(rtp, our_ssrc, my_ip, &my_port) == 0) {
                            transport_ok = 1;
                            break;
                        }
                        stream_rtp_close(rtp);
                        rtp = NULL;
                        if (attempt == 0)
                            slog("[watch] IP discovery failed; retrying with a fresh UDP socket\n");
                    }
                    if (!transport_ok) {
                        failed = 1;
                        snprintf(errmsg, sizeof(errmsg), "UDP IP discovery failed");
                        free(buf);
                        buf = NULL;
                        break;
                    }
                    json codecs = json::array({
                        {{"name", "opus"}, {"type", "audio"}, {"priority", 1000}, {"payload_type", 120}},
                        {{"name", "H264"}, {"type", "video"}, {"priority", 2000}, {"payload_type", 103},
                         {"rtx_payload_type", 104}, {"encode", false}, {"decode", true}}
                    });
                    send_json(ws, {
                        {"op", 1},
                        {"d", {
                            {"protocol", "udp"},
                            {"data", {{"address", my_ip}, {"port", my_port},
                                      {"mode", transport_mode_name}}},
                            {"codecs", codecs}
                        }}
                    });
                } else if (vop == 4) { /* SESSION_DESCRIPTION */
                    dave_version = (uint16_t)d.value("dave_protocol_version", 0);
                    std::string mode = json_str(d, "mode");
                    if (!mode.empty()) {
                        if (mode == "aead_aes256_gcm_rtpsize") {
                            transport_mode = STREAM_RTP_MODE_AES256_GCM_RTPSIZE;
                            transport_mode_name = "aead_aes256_gcm_rtpsize";
                        } else if (mode == "aead_xchacha20_poly1305_rtpsize") {
                            transport_mode = STREAM_RTP_MODE_XCHACHA20_POLY1305_RTPSIZE;
                            transport_mode_name = "aead_xchacha20_poly1305_rtpsize";
                        } else {
                            failed = 1;
                            snprintf(errmsg, sizeof(errmsg),
                                     "Unsupported transport encryption mode: %s", mode.c_str());
                            free(buf);
                            buf = NULL;
                            break;
                        }
                    }
                    slog("[watch] SESSION_DESCRIPTION mode=%s dave_v=%u\n",
                         transport_mode_name, (unsigned)dave_version);
                    if (d.contains("secret_key") && d["secret_key"].is_array() &&
                        d["secret_key"].size() == 32) {
                        uint8_t sk[32];
                        for (int i = 0; i < 32; i++) sk[i] = (uint8_t)d["secret_key"][i].get<int>();
                        if (stream_rtp_set_key_mode(rtp, sk, transport_mode) != 0) {
                            failed = 1;
                            snprintf(errmsg, sizeof(errmsg),
                                     "Could not install the stream transport key");
                            free(buf);
                            buf = NULL;
                            break;
                        }
                    } else {
                        failed = 1;
                        snprintf(errmsg, sizeof(errmsg),
                                 "Stream voice server sent no transport key");
                        free(buf);
                        buf = NULL;
                        break;
                    }
                    uint8_t *kp = NULL;
                    size_t kp_len = 0;
                    stream_dave_init(dave, dave_version, dave_group, self_uid, 0, 0, &kp, &kp_len);
                    if (kp && kp_len > 0) {
                        send_dave_bin(ws, 26, kp, kp_len);
                        free(kp);
                    }
                    stream_dave_set_remote_user(dave, streamer_id);
                    /* Receive-only video state: zero media SSRCs and no
                     * outbound streams. Real Discord clients send this before
                     * asking for media with opcode 15. */
                    send_json(ws, {
                        {"op", 12},
                        {"d", {
                            {"audio_ssrc", our_ssrc},
                            {"video_ssrc", 0},
                            {"rtx_ssrc", 0},
                            {"streams", json::array()}
                        }}
                    });
                    /* Empty RTCP receiver report, as native clients send on
                     * connect. It also establishes that this RTP connection is
                     * alive before the first media packet. */
                    uint8_t rr[8] = {0x80, 201, 0x00, 0x01, 0, 0, 0, 0};
                    rr[4] = (uint8_t)(our_ssrc >> 24);
                    rr[5] = (uint8_t)(our_ssrc >> 16);
                    rr[6] = (uint8_t)(our_ssrc >> 8);
                    rr[7] = (uint8_t)our_ssrc;
                    stream_rtp_send_rtcp_plain(rtp, rr, sizeof(rr));
                    send_json(ws, {{"op", 15}, {"d", {{"any", 100}}}});
                    live_since = now_ms();
                    sv_set_state(SV_LIVE);
                } else if (vop == 12) { /* VIDEO (remote user's streams) */
                    std::string uid = json_str(d, "user_id");
                    if (uid.empty() || uid == streamer_id) {
                        uint32_t vssrc = d.value("video_ssrc", 0u);
                        uint32_t assrc = d.value("audio_ssrc", 0u);
                        uint32_t rssrc = d.value("rtx_ssrc", 0u);
                        if (d.contains("streams") && d["streams"].is_array()) {
                            for (const auto &s : d["streams"]) {
                                if (!s.is_object()) continue;
                                if (s.value("ssrc", 0u) == vssrc) {
                                    if (s.contains("rtx_ssrc")) rssrc = s.value("rtx_ssrc", rssrc);
                                }
                            }
                        }
                        if (vssrc) video_ssrc = vssrc;
                        if (assrc) audio_ssrc = assrc;
                        if (rssrc) rtx_ssrc = rssrc;
                        if (video_ssrc) v->video_ssrc_known = 1;
                        slog("[watch] OP12 video_ssrc=%u audio_ssrc=%u rtx=%u\n",
                             video_ssrc, audio_ssrc, rtx_ssrc);
                    }
                } else if (vop == 14) { /* SESSION_UPDATE */
                    std::string codec = json_str(d, "video_codec");
                    if (!codec.empty() && !str_ieq(codec.c_str(), "H264")) {
                        failed = 1;
                        snprintf(errmsg, sizeof(errmsg), "Unsupported stream codec: %s", codec.c_str());
                        free(buf);
                        buf = NULL;
                        break;
                    }
                } else if (vop == 5) { /* SPEAKING */
                    std::string uid = json_str(d, "user_id");
                    if (uid.empty() || uid == streamer_id) {
                        uint32_t ssrc = d.value("ssrc", 0u);
                        if (ssrc && !audio_ssrc) audio_ssrc = ssrc;
                    }
                } else if (vop == 11) { /* CLIENTS_CONNECT */
                    if (d.contains("user_ids") && d["user_ids"].is_array()) {
                        for (const auto &u : d["user_ids"]) {
                            if (u.is_string()) stream_dave_add_user(dave, u.get<std::string>().c_str());
                        }
                        stream_dave_set_remote_user(dave, streamer_id);
                    }
                } else if (vop == 13) { /* CLIENT_DISCONNECT */
                    std::string uid = json_str(d, "user_id");
                    if (!uid.empty()) stream_dave_remove_user(dave, uid.c_str());
                    if (uid == streamer_id) {
                        failed = 1;
                        snprintf(errmsg, sizeof(errmsg), "Streamer disconnected");
                        free(buf);
                        buf = NULL;
                        break;
                    }
                } else if (vop == 21) { /* DAVE_PREPARE_TRANSITION */
                    uint16_t tid = (uint16_t)d.value("transition_id", 0);
                    uint16_t pv = (uint16_t)d.value("protocol_version", 0);
                    if (stream_dave_prepare_transition(dave, tid, pv))
                        send_json(ws, {{"op", 23}, {"d", {{"transition_id", tid}}}});
                    if (tid == 0) stream_dave_set_remote_user(dave, streamer_id);
                } else if (vop == 22) { /* DAVE_EXECUTE_TRANSITION */
                    uint16_t tid = (uint16_t)d.value("transition_id", 0);
                    stream_dave_execute_transition(dave, tid);
                    stream_dave_set_remote_user(dave, streamer_id);
                } else if (vop == 24) { /* DAVE_PREPARE_EPOCH */
                    uint16_t ep = (uint16_t)d.value("epoch", 0);
                    uint16_t pv = (uint16_t)d.value("protocol_version", 0);
                    uint8_t *kp = NULL;
                    size_t kp_len = 0;
                    stream_dave_prepare_epoch(dave, ep, pv, &kp, &kp_len);
                    if (kp && kp_len > 0) { send_dave_bin(ws, 26, kp, kp_len); free(kp); }
                    if (ep == 1) stream_dave_set_remote_user(dave, streamer_id);
                }
            }
            } catch (const std::exception &e) {
                /* One unexpected field type must not call std::terminate and
                 * take the whole payload (web panel included) down. */
                slog("[watch] ignored malformed voice message: %s\n", e.what());
            }
        }
        free(buf);
    }

done:
    if (failed && !errmsg[0]) snprintf(errmsg, sizeof(errmsg), "Watch failed");
    if (failed && errmsg[0]) sv_set_error(errmsg);
    if (rtp) stream_rtp_close(rtp);
    if (dave) stream_dave_destroy(dave);
    if (ws) stream_ws_close(ws);

    stream_native_end();
    sv->vq.close();
    sv->aq.close();
    stream_pip_clear();
    stream_gw_watch_cancel();

    pthread_mutex_lock(&sv->mtx);
    if (!failed) {
        if (sv->state != SV_ERROR) sv->state = SV_IDLE;
    }
    sv->running = 0;
    sv->starting = 0;
    sv->native_client = 0;
    pthread_cond_broadcast(&sv->idle_cv);
    pthread_mutex_unlock(&sv->mtx);
    slog("[watch] session ended (%s)%s%s\n",
         failed ? "error" : "stopped", errmsg[0] ? ": " : "", errmsg[0] ? errmsg : "");
}

static void *watch_thread(void *arg) {
    (void)arg;
    watch_thread_main();
    return NULL;
}

/* ------------------------------------------------------------------------- */
/* Public API                                                                */
/* ------------------------------------------------------------------------- */

int stream_view_start_watch(const char *stream_key, int native_audio,
                            uint32_t *out_sid,
                            char *err, size_t errcap) {
    if (err && errcap) err[0] = '\0';
    if (out_sid) *out_sid = 0;
    if (!stream_key || !key_is_valid(stream_key)) {
        if (err && errcap) snprintf(err, errcap, "Invalid stream key");
        return -1;
    }
    if (native_audio && !stream_native_available()) {
        if (err && errcap) snprintf(err, errcap, "Native PS5 decoder is not available");
        return -1;
    }

    pthread_mutex_lock(&g_start_mtx);
    pthread_mutex_lock(&g_sv.mtx);
    if (g_sv.running || g_sv.starting) {
        g_sv.stop_flag.store(1);
        g_sv.vq.close();
        g_sv.aq.close();
        pthread_mutex_unlock(&g_sv.mtx);
        if (g_sv.running) {
            stream_gw_watch_cancel();
        }
        struct timespec ts;
        clock_gettime(CLOCK_REALTIME, &ts);
        ts.tv_sec += 3;
        pthread_mutex_lock(&g_sv.mtx);
        while (g_sv.running || g_sv.starting) {
            if (pthread_cond_timedwait(&g_sv.idle_cv, &g_sv.mtx, &ts) == ETIMEDOUT) break;
        }
        int still = g_sv.running || g_sv.starting;
        pthread_mutex_unlock(&g_sv.mtx);
        if (still) {
            if (err && errcap) snprintf(err, errcap, "Previous stream is still closing");
            pthread_mutex_unlock(&g_start_mtx);
            return -2;
        }
    }

    /* A previous browser handler may still be draining the (already closed)
     * media queues.  Do not reuse those queues or zero the client counters
     * under it: a stale handler would otherwise consume the new session's
     * first keyframe and could make the watchdog stop the new watch. */
    pthread_mutex_lock(&g_sv.mtx);
    g_sv.vq.close();
    g_sv.aq.close();
    struct timespec viewer_deadline;
    clock_gettime(CLOCK_REALTIME, &viewer_deadline);
    viewer_deadline.tv_sec += 5;
    while (g_sv.clients_active > 0) {
        if (pthread_cond_timedwait(&g_sv.idle_cv, &g_sv.mtx, &viewer_deadline) == ETIMEDOUT)
            break;
    }
    if (g_sv.clients_active > 0) {
        pthread_mutex_unlock(&g_sv.mtx);
        if (err && errcap) snprintf(err, errcap, "Previous viewer is still closing");
        pthread_mutex_unlock(&g_start_mtx);
        return -2;
    }

    /* Reset everything for the new session. */
    g_sv.starting = 1;
    g_sv.stop_flag.store(0);
    g_sv.error[0] = '\0';
    snprintf(g_sv.key, sizeof(g_sv.key), "%s", stream_key);
    g_sv.name[0] = '\0';
    g_sv.codec[0] = '\0';
    g_sv.width = g_sv.height = 0;
    g_sv.info_ready = 0;
    g_sv.info_ready_ms = 0;
    g_sv.audio_ready = 0;
    g_sv.clients_started = 0;
    g_sv.clients_active = 0;
    g_sv.native_audio = native_audio ? 1 : 0;
    g_sv.native_client = 0;
    g_sv.video_client = 0;
    g_sv.audio_client = 0;
    g_sv.clients_zero_ms = 0;
    g_sv.vinit.clear();
    g_sv.ainit.clear();
    g_sv.vq.reset();
    g_sv.aq.reset();
    g_sv.state = SV_WAIT;
    g_sv.sid = g_sv.next_sid++;
    if (g_sv.sid == 0) g_sv.sid = g_sv.next_sid++;
    uint32_t sid = g_sv.sid;
    pthread_mutex_unlock(&g_sv.mtx);

    char name[128] = {0};
    if (stream_gw_get_stream_name(stream_key, name, sizeof(name)) == 0) {
        pthread_mutex_lock(&g_sv.mtx);
        snprintf(g_sv.name, sizeof(g_sv.name), "%s", name);
        pthread_mutex_unlock(&g_sv.mtx);
    }

    int wrc = -1;
    for (int i = 0; i < 40; i++) {
        wrc = stream_gw_watch_begin(stream_key);
        if (wrc != -2) break;
        usleep(50000);
    }
    if (wrc != 0) {
        pthread_mutex_lock(&g_sv.mtx);
        snprintf(g_sv.error, sizeof(g_sv.error), "%s",
                 wrc == -2 ? "Previous watch is still stopping"
                           : "Join a Discord voice channel first");
        g_sv.state = SV_ERROR;
        g_sv.starting = 0;
        pthread_cond_broadcast(&g_sv.idle_cv);
        pthread_mutex_unlock(&g_sv.mtx);
        if (err && errcap) snprintf(err, errcap, "%s",
                                     wrc == -2 ? "Previous watch is still stopping"
                                               : "Join a Discord voice channel first");
        pthread_mutex_unlock(&g_start_mtx);
        return wrc == -2 ? -2 : -1;
    }

    pthread_mutex_lock(&g_sv.mtx);
    g_sv.running = 1;
    g_sv.starting = 0;
    pthread_cond_broadcast(&g_sv.idle_cv);
    pthread_mutex_unlock(&g_sv.mtx);

    pthread_t th;
    if (pthread_create(&th, NULL, watch_thread, NULL) != 0) {
        stream_gw_watch_cancel();
        pthread_mutex_lock(&g_sv.mtx);
        g_sv.running = 0;
        g_sv.starting = 0;
        snprintf(g_sv.error, sizeof(g_sv.error), "Could not start the viewer thread");
        g_sv.state = SV_ERROR;
        pthread_cond_broadcast(&g_sv.idle_cv);
        pthread_mutex_unlock(&g_sv.mtx);
        if (err && errcap) snprintf(err, errcap, "Could not start the viewer thread");
        pthread_mutex_unlock(&g_start_mtx);
        return -1;
    }
    pthread_detach(th);
    if (out_sid) *out_sid = sid;
    pthread_mutex_unlock(&g_start_mtx);
    return 0;
}

void stream_view_stop_watch(uint32_t sid) {
    pthread_mutex_lock(&g_sv.mtx);
    if (sid != 0 && sid != g_sv.sid) {
        pthread_mutex_unlock(&g_sv.mtx);
        return;
    }
    g_sv.stop_flag.store(1);
    g_sv.vq.close();
    g_sv.aq.close();
    pthread_mutex_unlock(&g_sv.mtx);
    stream_pip_clear();
    stream_gw_watch_cancel();
}

int stream_view_get_name(char *out, size_t cap) {
    if (!out || cap == 0) return -1;
    out[0] = '\0';
    pthread_mutex_lock(&g_sv.mtx);
    snprintf(out, cap, "%s", g_sv.name);
    pthread_mutex_unlock(&g_sv.mtx);
    return out[0] ? 0 : -1;
}

int stream_view_info_json_alloc(char **out) {
    if (!out) return -1;
    *out = NULL;
    try {
        json j = json::object();
        pthread_mutex_lock(&g_sv.mtx);
        try {
            j["active"] = g_sv.running ? true : false;
            j["state"] = g_sv.state;
            j["sid"] = g_sv.sid;
            j["key"] = g_sv.key;
            j["name"] = g_sv.name;
            j["error"] = g_sv.error;
            j["ready"] = (g_sv.running && g_sv.info_ready && !g_sv.vinit.empty()) ? true : false;
            j["codec"] = g_sv.codec;
            j["width"] = g_sv.width;
            j["height"] = g_sv.height;
            j["audio"] = g_sv.audio_ready ? true : false;
        } catch (...) {
            pthread_mutex_unlock(&g_sv.mtx);
            throw;
        }
        pthread_mutex_unlock(&g_sv.mtx);
        std::string s = j.dump();
        char *buf = (char *)malloc(s.size() + 1);
        if (!buf) return -1;
        memcpy(buf, s.c_str(), s.size() + 1);
        *out = buf;
        return (int)s.size();
    } catch (const std::exception &) {
        return -1;
    }
}

void stream_view_http_stream(int fd, int audio) {
    struct timeval tv = {5, 0};
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    int nodelay = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &nodelay, sizeof(nodelay));

    std::vector<uint8_t> init;
    const char *ctype = audio ? "audio/mp4" : "video/mp4";

    pthread_mutex_lock(&g_sv.mtx);
    if (!g_sv.running || !g_sv.info_ready ||
        (audio ? g_sv.ainit.empty() : g_sv.vinit.empty())) {
        pthread_mutex_unlock(&g_sv.mtx);
        send_http_error(fd, 503, "Stream is not ready.\n");
        return;
    }
    if (audio) {
        if (g_sv.audio_client) { pthread_mutex_unlock(&g_sv.mtx); send_http_error(fd, 503, "Audio viewer already connected.\n"); return; }
        g_sv.audio_client = 1;
        try {
            init = g_sv.ainit;
        } catch (const std::bad_alloc &) {
            g_sv.audio_client = 0;
            pthread_mutex_unlock(&g_sv.mtx);
            send_http_error(fd, 503, "Out of memory preparing the audio player.\n");
            return;
        }
    } else {
        if (g_sv.video_client) { pthread_mutex_unlock(&g_sv.mtx); send_http_error(fd, 503, "Video viewer already connected.\n"); return; }
        g_sv.video_client = 1;
        try {
            init = g_sv.vinit;
        } catch (const std::bad_alloc &) {
            g_sv.video_client = 0;
            pthread_mutex_unlock(&g_sv.mtx);
            send_http_error(fd, 503, "Out of memory preparing the video player.\n");
            return;
        }
    }
    g_sv.clients_started = 1;
    g_sv.clients_active++;
    g_sv.clients_zero_ms = 0;
    pthread_mutex_unlock(&g_sv.mtx);

    char hdr[256];
    int hlen = snprintf(hdr, sizeof(hdr),
        "HTTP/1.1 200 OK\r\n"
        "Content-Type: %s\r\n"
        "Cache-Control: no-store\r\n"
        "Transfer-Encoding: chunked\r\n"
        "X-Content-Type-Options: nosniff\r\n"
        "X-Frame-Options: DENY\r\n"
        "Connection: close\r\n\r\n",
        ctype);
    int ok = send_all(fd, hdr, (size_t)hlen);
    if (ok) ok = send_chunk(fd, init.data(), init.size());

    MediaQueue &q = audio ? g_sv.aq : g_sv.vq;
    while (ok) {
        uint8_t *data = NULL;
        size_t len = 0;
        if (!q.pop(&data, &len)) break;
        ok = send_chunk(fd, data, len);
        free(data);
    }
    if (ok) send_all(fd, "0\r\n\r\n", 5);

    pthread_mutex_lock(&g_sv.mtx);
    if (audio) g_sv.audio_client = 0;
    else g_sv.video_client = 0;
    if (g_sv.clients_active > 0) g_sv.clients_active--;
    if (g_sv.clients_active == 0) {
        g_sv.clients_zero_ms = now_ms();
        pthread_cond_broadcast(&g_sv.idle_cv);
    }
    pthread_mutex_unlock(&g_sv.mtx);
}
