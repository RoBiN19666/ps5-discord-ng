extern "C" {
#include "discord_ident.h"
#include "presence.h"
#include "stream_avcap.h"
#include "stream_dave.h"
#include "stream_gw.h"
#include "stream_log.h"
#include "stream_native.h"
#include "stream_notify.h"
#include "pad_monitor.h"
#include "stream_pip.h"
#include "stream_rtp.h"
#include "stream_sfx.h"
#include "stream_ws.h"
}

#include <nlohmann/json.hpp>
#include <openssl/aead.h>
#include <openssl/sha.h>
#include <ps5/mdbg.h>

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <map>
#include <pthread.h>
#include <string>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <time.h>
#include <unistd.h>
#include <vector>

using json = nlohmann::json;

extern "C" int sceKernelGetOpenPsId(uint8_t out[16]) __attribute__((weak));
extern "C" int ps5_bridge_write(pid_t pid, uintptr_t addr, const void *buf, size_t len);
extern "C" int ps5_bridge_read(pid_t pid, uintptr_t addr, void *buf, size_t len);
extern "C" int ps5_bridge_claim_payload(pid_t pid, uintptr_t state_addr, uintptr_t prio_addr);
extern "C" int shellui_native_gateway_status(void);

/* ShellUI cave offsets shared with src/main.c and caves/shellui_cave.c. */
#define GW_SH_READY_OFF 0x1acu
#define GW_SH_PHASE_OFF 0x1b0u
#define GW_SH_PRIO_OFF  0x1b4u
static std::atomic<int> g_sh_pid{0};
static std::atomic<uintptr_t> g_sh_cave{0};

extern "C" void stream_gw_set_shellui(int shell_pid, uintptr_t cave) {
    g_sh_pid.store(shell_pid);
    g_sh_cave.store(cave);
}

/* ready=0/1 and phase=0/1/2/3 are written together so the cave never sees a
 * stale READY flag after a reconnect. */
static int gw_shell_set_state(int ready, uint32_t phase) {
    int pid = g_sh_pid.load();
    uintptr_t cave = g_sh_cave.load();
    if (pid <= 0 || !cave) return -1;
    uint32_t v[2] = { ready ? 1u : 0u, phase };
    return ps5_bridge_write(pid, cave + GW_SH_READY_OFF, v, sizeof(v));
}

static int gw_shell_clear_priority(void) {
    int pid = g_sh_pid.load();
    uintptr_t cave = g_sh_cave.load();
    if (pid <= 0 || !cave) return -1;
    uint32_t v = 0;
    return ps5_bridge_write(pid, cave + GW_SH_PRIO_OFF, &v, sizeof(v));
}

/* 1 = payload owns IDENTIFY (phase 2 written), 0 = native asked first,
 * -1 = attach/read/write failed. With no ShellUI configured there is nobody
 * to race against. */
static int gw_shell_claim_payload(void) {
    int pid = g_sh_pid.load();
    uintptr_t cave = g_sh_cave.load();
    if (pid <= 0 || !cave) return 1;
    return ps5_bridge_claim_payload(pid, cave + GW_SH_READY_OFF,
                                    cave + GW_SH_PRIO_OFF);
}

/* ---- Vault reader (byte-for-byte compatible with src/vault.c) ---- */
static const uint8_t VAULT_MAGIC[8] = {'D','S','C','N','G','V','0','1'};
#define VAULT_PATH "/data/discord-ng/vault.bin"
#define TOKEN_FALLBACK_PATH "/data/discord-ng/token.txt"
#define REAUTH_PATH "/data/discord-ng/reauth"

struct vault_creds {
    uint32_t raw_mode;
    char token[256];
    char username[64];
};

struct vault_file_hdr {
    uint8_t  magic[8];
    uint8_t  salt[16];
    uint8_t  iv[12];
    uint32_t ct_len;
    uint8_t  tag[16];
};

static void vault_get_console_id(uint8_t out[16]) {
    memset(out, 0, 16);
    if (sceKernelGetOpenPsId && sceKernelGetOpenPsId(out) == 0) {
        int nz = 0;
        for (int i = 0; i < 16; i++) nz |= out[i];
        if (nz) return;
    }
    char uuid[64] = {0};
    size_t sz = sizeof(uuid);
    if (sysctlbyname("kern.hostuuid", uuid, &sz, NULL, 0) == 0 && sz > 0) {
        uint8_t h[32];
        SHA256((const uint8_t *)uuid, sz, h);
        memcpy(out, h, 16);
    }
}

static int load_discord_token(std::string &out_token, std::string &out_user) {
    int fd = open(VAULT_PATH, O_RDONLY);
    if (fd >= 0) {
        vault_file_hdr hdr;
        if (read(fd, &hdr, sizeof(hdr)) == (ssize_t)sizeof(hdr) &&
            memcmp(hdr.magic, VAULT_MAGIC, 8) == 0 &&
            hdr.ct_len == sizeof(vault_creds)) {
            uint8_t ct_and_tag[sizeof(vault_creds) + 16];
            if (read(fd, ct_and_tag, hdr.ct_len) == (ssize_t)hdr.ct_len) {
                memcpy(ct_and_tag + hdr.ct_len, hdr.tag, 16);
                uint8_t psid[16];
                vault_get_console_id(psid);
                const char *domain = "ps5-discord-ng-vault-v1";
                uint8_t material[64];
                size_t dlen = strlen(domain);
                memcpy(material, domain, dlen);
                memcpy(material + dlen, psid, 16);
                memcpy(material + dlen + 16, hdr.salt, 16);
                uint8_t key[32];
                SHA256(material, dlen + 32, key);

                EVP_AEAD_CTX ctx;
                EVP_AEAD_CTX_zero(&ctx);
                vault_creds creds;
                memset(&creds, 0, sizeof(creds));
                size_t pt_len = 0;
                if (EVP_AEAD_CTX_init(&ctx, EVP_aead_aes_256_gcm(), key, 32, 16, NULL) &&
                    EVP_AEAD_CTX_open(&ctx, (uint8_t *)&creds, &pt_len, sizeof(creds),
                                      hdr.iv, sizeof(hdr.iv),
                                      ct_and_tag, hdr.ct_len + 16, NULL, 0)) {
                    EVP_AEAD_CTX_cleanup(&ctx);
                    close(fd);
                    creds.token[sizeof(creds.token) - 1] = '\0';
                    creds.username[sizeof(creds.username) - 1] = '\0';
                    out_token = creds.token;
                    out_user = creds.username;
                    log_redact_secret(creds.token);
                    log_redact_secret(creds.username);
                    slog("[gw] loaded token from vault.bin\n");
                    return 0;
                }
                EVP_AEAD_CTX_cleanup(&ctx);
            }
        }
        close(fd);
    }

    FILE *f = fopen(TOKEN_FALLBACK_PATH, "rb");
    if (f) {
        char buf[300] = {0};
        if (fgets(buf, sizeof(buf), f)) {
            size_t n = strlen(buf);
            while (n > 0 && (buf[n - 1] == '\r' || buf[n - 1] == '\n' || buf[n - 1] == ' '))
                buf[--n] = '\0';
            if (n > 10) {
                out_token = buf;
                fclose(f);
                log_redact_secret(buf);
                slog("[gw] loaded token from token.txt\n");
                return 0;
            }
        }
        fclose(f);
    }
    return -1;
}

static uint64_t now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)(ts.tv_nsec / 1000000ULL);
}

/* ---- Global coordinator state ---- */
static pthread_mutex_t g_mtx = PTHREAD_MUTEX_INITIALIZER;
static std::atomic<int> g_quit{0};
static std::atomic<int> g_reauth{0};
static pthread_t g_gw_thr;
static int g_gw_thr_started = 0;

static std::string g_token;
static stream_ws_t *g_main_ws = NULL;

static stream_status_t g_st;
static std::string g_session_id;
static std::string g_voice_session_id;

/* ---- Watched / watchable streams ---- */

struct user_info {
    std::string name;
};

struct watched_stream {
    std::string key;
    std::string guild_id;
    std::string channel_id;
    std::string user_id;
    std::string name;
};

struct stream_watch_state {
    int active = 0;
    int send_pending = 0;
    int sent = 0;
    int stop_pending = 0;
    int have_create = 0;
    int have_server = 0;
    int ready = 0;
    int ended = 0;
    int error = 0;
    int use_bridge = 0;
    uint64_t send_deadline_ms = 0;
    std::string key;
    std::string streamer_id;
    std::string self_user_id;
    std::string session_id;
    std::string rtc_server_id;
    std::string rtc_channel_id;
    std::string endpoint;
    std::string token;
    std::string error_msg;
};

static std::map<std::string, watched_stream> g_streams;
/* Last known voice channel per guild user, used only for join/leave cues. */
static std::map<std::string, std::string> g_voice_peer_chan;
/* Participants of the current DM/group call, used for the same cues. */
static std::map<std::string, std::string> g_dm_voice_peers;
static bool g_dm_peer_map_valid = false;
static std::map<std::string, user_info> g_user_names;
static stream_watch_state g_watch;
static std::string g_call_sync_channel;
static int g_call_sync_pending = 0;

static std::string jstr(const json &j, const char *k) {
    if (!j.is_object() || !j.contains(k)) return std::string();
    const json &v = j[k];
    return v.is_string() ? v.get<std::string>() : std::string();
}

static std::string stream_key_owner(const std::string &key) {
    auto p = key.rfind(':');
    return (p == std::string::npos) ? std::string() : key.substr(p + 1);
}

static bool stream_key_is_self(const std::string &key, const std::string &uid) {
    if (key.empty() || uid.empty()) return false;
    if (key.size() <= uid.size()) return false;
    size_t at = key.size() - uid.size();
    return key[at - 1] == ':' && key.compare(at, uid.size(), uid) == 0;
}

static std::string make_stream_key(const std::string &gid, const std::string &cid,
                                   const std::string &uid) {
    if (gid.empty()) return "call:" + cid + ":" + uid;
    return "guild:" + gid + ":" + cid + ":" + uid;
}

/* A payload restart while Go Live is active leaves Discord holding the
 * previous stream.  The gateway only answers a new STREAM_CREATE after that
 * stream is deleted, and the new process no longer knows its key.  Persist
 * the self stream key across the restart so the next start can delete it. */
static const char *kPendingSelfStreamKeyPath = "/data/discord-ng/pending_stream.key";

static void persist_self_stream_key(const std::string &key) {
    if (key.empty()) return;
    int fd = open(kPendingSelfStreamKeyPath, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0) return;
    const char *p = key.data();
    size_t left = key.size();
    while (left) {
        ssize_t n = write(fd, p, left);
        if (n <= 0) break;
        p += n;
        left -= (size_t)n;
    }
    fsync(fd);
    close(fd);
}

static void clear_persisted_self_stream_key(void) {
    unlink(kPendingSelfStreamKeyPath);
}

static std::string load_persisted_self_stream_key(void) {
    int fd = open(kPendingSelfStreamKeyPath, O_RDONLY);
    if (fd < 0) return std::string();
    char buf[192];
    ssize_t n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n <= 0) return std::string();
    buf[n] = '\0';
    std::string key(buf);
    while (!key.empty() &&
           (key.back() == '\n' || key.back() == '\r' || key.back() == ' '))
        key.pop_back();
    if (key.size() >= 160 ||
        (key.rfind("call:", 0) != 0 && key.rfind("guild:", 0) != 0)) {
        clear_persisted_self_stream_key();
        return std::string();
    }
    return key;
}

/* STREAM_DELETE for the watched key.  A delete before the stream ever became
 * usable is a rejection (stream_full, no permission, ...), not a normal end;
 * preserve the reason so the UI can show it. */
static void watch_mark_deleted_locked(const std::string &reason) {
    if (!g_watch.active) return;
    if (!g_watch.ready) {
        g_watch.error = 1;
        g_watch.error_msg = reason.empty() ? "Stream unavailable"
                                            : "Stream unavailable (" + reason + ")";
    } else {
        g_watch.ended = 1;
        if (!reason.empty()) g_watch.error_msg = "Stream closed (" + reason + ")";
    }
    g_watch.ready = 0;
}

static std::string display_name_locked(const std::string &uid) {
    auto it = g_user_names.find(uid);
    if (it != g_user_names.end() && !it->second.name.empty()) return it->second.name;
    return "User " + uid;
}

static void collect_user_json(const json &u, const std::string &nick,
                              std::map<std::string, user_info> &out) {
    if (!u.is_object()) return;
    std::string id = (u.contains("id") && u["id"].is_string()) ? u["id"].get<std::string>() : "";
    if (id.empty()) return;

    std::string username = (u.contains("username") && u["username"].is_string())
                               ? u["username"].get<std::string>() : "";
    std::string global = (u.contains("global_name") && u["global_name"].is_string())
                             ? u["global_name"].get<std::string>() : "";

    user_info info;
    if (!nick.empty()) info.name = nick;
    else if (!global.empty()) info.name = global;
    else info.name = username;
    if (info.name.empty()) info.name = "User " + id;
    out[id] = std::move(info);
}

static void collect_member_json(const json &m, std::map<std::string, user_info> &out) {
    if (!m.is_object()) return;
    std::string nick = (m.contains("nick") && m["nick"].is_string())
                           ? m["nick"].get<std::string>() : "";
    if (m.contains("user") && m["user"].is_object())
        collect_user_json(m["user"], nick, out);
    else
        collect_user_json(m, nick, out);
}

static void collect_guild_users(const json &g, std::map<std::string, user_info> &out) {
    if (!g.is_object()) return;
    if (g.contains("members") && g["members"].is_array()) {
        for (const auto &m : g["members"]) collect_member_json(m, out);
    }
    if (g.contains("voice_states") && g["voice_states"].is_array()) {
        for (const auto &vs : g["voice_states"]) {
            if (!vs.is_object()) continue;
            if (vs.contains("member") && vs["member"].is_object())
                collect_member_json(vs["member"], out);
            else if (vs.contains("user") && vs["user"].is_object())
                collect_user_json(vs["user"], "", out);
        }
    }
}

static void collect_ready_users(const json &d, std::map<std::string, user_info> &out) {
    if (d.contains("users") && d["users"].is_array()) {
        for (const auto &u : d["users"]) collect_user_json(u, "", out);
    }
    if (d.contains("merged_members") && d["merged_members"].is_array()) {
        for (const auto &arr : d["merged_members"]) {
            if (!arr.is_array()) continue;
            for (const auto &m : arr) collect_member_json(m, out);
        }
    }
    if (d.contains("guilds") && d["guilds"].is_array()) {
        for (const auto &g : d["guilds"]) collect_guild_users(g, out);
    }
}

static void merge_users_locked(const std::map<std::string, user_info> &found) {
    for (const auto &kv : found) g_user_names[kv.first] = kv.second;
    /* Refresh names already attached to known streams. */
    for (auto &kv : g_streams) {
        auto it = g_user_names.find(kv.second.user_id);
        if (it != g_user_names.end()) {
            kv.second.name = it->second.name;
        }
    }
}

static void apply_voice_state_locked(const json &vs, const std::string &gid,
                                     std::string *started = nullptr,
                                     std::string *started_key = nullptr,
                                     bool announce = false) {
    if (!vs.is_object()) return;
    std::string uid = (vs.contains("user_id") && vs["user_id"].is_string())
                          ? vs["user_id"].get<std::string>() : "";
    if (uid.empty()) return;
    std::string cid = (vs.contains("channel_id") && vs["channel_id"].is_string())
                          ? vs["channel_id"].get<std::string>() : "";
    bool live = vs.contains("self_stream") && vs["self_stream"].is_boolean() &&
                vs["self_stream"].get<bool>() && !cid.empty();

    const std::string self_uid = g_st.user_id;
    const bool self_in_voice = g_st.in_voice != 0;
    const std::string self_gid = g_st.guild_id;
    const std::string self_chan = g_st.channel_id;
    const bool is_self = uid == self_uid;

    /* Peer join/leave sounds for the voice channel the user is in.  The map
     * is populated silently from READY, so mute/deafen updates never look like
     * a fresh join. */
    if (!gid.empty() && !is_self) {
        const std::string map_key = gid + "\n" + uid;
        auto mit = g_voice_peer_chan.find(map_key);
        std::string old_cid = mit == g_voice_peer_chan.end() ? std::string() : mit->second;
        if (announce && self_in_voice && self_gid == gid && cid != old_cid) {
            if (cid == self_chan) stream_sfx_play(STREAM_SFX_JOIN);
            else if (old_cid == self_chan) stream_sfx_play(STREAM_SFX_LEAVE);
        }
        if (cid.empty()) g_voice_peer_chan.erase(map_key);
        else g_voice_peer_chan[map_key] = cid;
    }

    bool had_call_stream = false;
    if (announce && !is_self && self_in_voice) {
        for (const auto &kv : g_streams) {
            if (kv.second.user_id == uid && kv.second.guild_id == gid &&
                gid == self_gid && kv.second.channel_id == self_chan) {
                had_call_stream = true;
                break;
            }
        }
    }

    std::string new_key = live ? make_stream_key(gid, cid, uid) : std::string();
    bool was_live = live && !new_key.empty() &&
                    g_streams.find(new_key) != g_streams.end();

    /* Drop any previous entry of this user in this guild/call. */
    for (auto it = g_streams.begin(); it != g_streams.end();) {
        if (it->second.user_id == uid && it->second.guild_id == gid)
            it = g_streams.erase(it);
        else
            ++it;
    }

    if (live) {
        watched_stream s;
        s.key = new_key;
        s.guild_id = gid;
        s.channel_id = cid;
        s.user_id = uid;
        s.name = display_name_locked(uid);
        std::string streamer_name = s.name.empty() ? uid : s.name;
        bool self = uid == std::string(g_st.user_id);
        bool same_call = g_st.in_voice &&
                         cid == std::string(g_st.channel_id) &&
                         gid == std::string(g_st.guild_id);
        g_streams[s.key] = std::move(s);
        if (started && !was_live && !self && same_call) {
            *started = streamer_name;
            if (started_key) *started_key = new_key;
        }
    }

    if (announce && !live && had_call_stream && !is_self)
        stream_sfx_play(STREAM_SFX_STREAM_END);
}

static void update_streams_from_guild_locked(const json &g) {
    if (!g.is_object()) return;
    std::string gid = (g.contains("id") && g["id"].is_string()) ? g["id"].get<std::string>() : "";
    if (gid.empty()) return;
    for (auto it = g_streams.begin(); it != g_streams.end();) {
        if (it->second.guild_id == gid) it = g_streams.erase(it);
        else ++it;
    }
    if (g.contains("voice_states") && g["voice_states"].is_array()) {
        for (const auto &vs : g["voice_states"]) apply_voice_state_locked(vs, gid);
    }
}

static void reset_streams_from_ready_locked(const json &d) {
    g_streams.clear();
    g_voice_peer_chan.clear();
    g_dm_voice_peers.clear();
    g_dm_peer_map_valid = false;
    if (d.contains("guilds") && d["guilds"].is_array()) {
        for (const auto &g : d["guilds"]) update_streams_from_guild_locked(g);
    }
}

/* ---- Rich Presence game icons ----
 * Discord only shows an image from an outside URL after it is registered
 * through the external-assets endpoint of an application, and the activity must
 * carry that application's ID. The URL points at the icon Worker (icon-worker/),
 * which Discord's media proxy fetches; the console itself only talks to Discord,
 * never to Sony. Leave either define empty to send name-only presence. */
#define DNG_PRESENCE_APP_ID "1578099828519469197"
#define DNG_ICON_BASE       "https://ps5-discord-ng-icons.mcdoogledude.workers.dev"

static std::map<std::string, std::string> g_icon_cache; /* tid -> "mp:external/..." ("" = pending/none) */
static std::atomic<int> g_pres_dirty{0};

struct icon_job { std::string tid, token; };

/* Retail title IDs only: four letters + five digits (PPSA01474, CUSA11826). */
static bool is_title_id(const std::string &tid) {
    if (tid.size() != 9) return false;
    for (size_t i = 0; i < 9; i++) {
        char c = tid[i];
        if (i < 4 ? (c < 'A' || c > 'Z') : (c < '0' || c > '9')) return false;
    }
    return true;
}

static std::string discord_external_asset(const std::string &url, const std::string &token) {
    std::string path = std::string("/api/v9/applications/") + DNG_PRESENCE_APP_ID + "/external-assets";
    std::string hdrs = std::string("Origin: https://discord.com\r\nReferer: https://discord.com/channels/@me\r\n") +
                       dng_ident_rest_headers() +
                       "Authorization: " + token + "\r\nContent-Type: application/json\r\n";
    std::string req = json({{"urls", json::array({url})}}).dump();
    char *body = NULL;
    int st = stream_https_request("discord.com", "POST", path.c_str(), hdrs.c_str(), req.c_str(), &body, 16 * 1024);
    std::string asset;
    if (st == 200 && body) {
        json j = json::parse(body, nullptr, false);
        if (j.is_array() && !j.empty() && j[0].contains("external_asset_path") &&
            j[0]["external_asset_path"].is_string())
            asset = "mp:" + j[0]["external_asset_path"].get<std::string>();
    } else {
        slog("[presence] Discord external-assets failed (HTTP %d)\n", st);
    }
    free(body);
    return asset;
}

static void *icon_thread(void *arg) {
    icon_job *job = (icon_job *)arg;
    std::string url = std::string(DNG_ICON_BASE) + "/icon/" + job->tid + ".png";
    std::string asset = discord_external_asset(url, job->token);
    if (!asset.empty()) {
        pthread_mutex_lock(&g_mtx);
        g_icon_cache[job->tid] = asset;
        pthread_mutex_unlock(&g_mtx);
        g_pres_dirty.store(1);
        slog("[presence] game icon ready for %s\n", job->tid.c_str());
    }
    delete job;
    return NULL;
}

/* Returns the cached asset for tid, starting a background lookup on first use. */
static std::string presence_icon(const std::string &tid) {
    if (!DNG_PRESENCE_APP_ID[0] || !DNG_ICON_BASE[0] || !is_title_id(tid)) return "";
    pthread_mutex_lock(&g_mtx);
    auto it = g_icon_cache.find(tid);
    std::string asset = it != g_icon_cache.end() ? it->second : "";
    bool start = it == g_icon_cache.end();
    if (start) g_icon_cache[tid] = "";
    std::string token = g_token;
    pthread_mutex_unlock(&g_mtx);
    if (start) {
        pthread_t th;
        icon_job *job = new icon_job{tid, token};
        if (pthread_create(&th, NULL, icon_thread, job) == 0) pthread_detach(th);
        else delete job;
    }
    return asset;
}

/* Stream start request & server-update handshake */
static int g_want_stream = 0;
static int g_stream_retry_cnt = 0;
/* Earliest time the next STREAM_CREATE may go out (retry backoff, or a pause
 * after deleting a stream Discord still holds for us). */
static uint64_t g_stream_not_before_ms = 0;
/* Last stream we deleted: Discord echoes it back as a STREAM_CREATE without an
 * RTC server, which must not trigger another delete. */
static std::string g_last_deleted_key;
static uint64_t g_last_deleted_ms = 0;
static int g_want_stop = 0;
static int g_waiting_voice_claim = 0;
static int g_use_bridge = 0;
static uint64_t g_connect_start_ms = 0;
static stream_avcap_cfg_t g_req_cfg = { 1280, 720, 30, 5000000, 128000, 0 };

/* ---- SceDiscordDaemon (libdiscord.sprx) bridge cave layout ---- */
struct dd_bridge_ctx {
    uint64_t magic;              /* 0x00: "DSCNGDD2" */
    uint64_t ld_base;            /* 0x08 */
    uint64_t orig_gw_send;       /* 0x10 */
    uint64_t orig_ws_poll;       /* 0x18 */
    uint64_t fn_ws_send_text;    /* 0x20 */
    uint64_t fn_json_get;        /* 0x28 */
    uint64_t fn_json_as_str;     /* 0x30 */
    uint64_t fn_free_sized;      /* 0x38 */
    uint64_t gw_ws;              /* 0x40 */
    uint64_t cnt_gw_send;        /* 0x48 */
    uint64_t cnt_ws_poll;        /* 0x50 */
    uint64_t cnt_cmd_sent;       /* 0x58 */
    uint32_t sc_seq;             /* 0x60 */
    uint32_t ssu_seq;            /* 0x64 */
    uint32_t cmd_ready;          /* 0x68 */
    uint32_t cmd_len;            /* 0x6c */
    uint64_t last_poll_ws;       /* 0x70 */
    uint64_t last_poll_state;    /* 0x78 */
    char cmd_json[512];          /* 0x80 */
    char sc_stream_key[128];     /* 0x280 */
    char sc_rtc_server_id[32];   /* 0x300 */
    char sc_rtc_channel_id[32];  /* 0x320 */
    char ssu_stream_key[128];    /* 0x340 */
    char ssu_endpoint[128];      /* 0x3c0 */
    char ssu_token[128];         /* 0x440 */

    /* Fields added after the original 0x4c0 layout. */
    uint8_t _pad_after_ssu_a[4];
    uint32_t self_update_seq;     /* 0x4c4 */
    uint8_t _pad_after_ssu_b[0x534 - 0x4c8];
    uint32_t self_viewer_ids_seq; /* 0x534 */
    uint8_t _pad_after_ssu_c[0x548 - 0x538];
    uint32_t watch_sc_seq;        /* 0x548 */
    uint32_t watch_ssu_seq;       /* 0x54c */
    char watch_key[128];          /* 0x550 */
    char watch_rtc_server_id[32]; /* 0x5d0 */
    char watch_rtc_channel_id[32];/* 0x5f0 */
    char watch_endpoint[128];     /* 0x610 */
    char watch_token[128];        /* 0x690 */
    char self_user_id[32];        /* 0x710 */
    uint32_t watch_delete_seq;    /* 0x730 */
    uint32_t watch_update_seq;    /* 0x734 */
    uint32_t watch_paused;        /* 0x738 */
    uint32_t self_viewer_count;   /* 0x73c */
    char watch_delete_reason[64]; /* 0x740 */
};

static_assert(offsetof(dd_bridge_ctx, watch_key) == 0x550, "discord cave watch_key offset");
static_assert(offsetof(dd_bridge_ctx, watch_token) == 0x690, "discord cave watch_token offset");
static_assert(offsetof(dd_bridge_ctx, watch_sc_seq) == 0x548, "discord cave watch sequence offset");
static_assert(offsetof(dd_bridge_ctx, self_user_id) == 0x710, "discord cave self user offset");
static_assert(offsetof(dd_bridge_ctx, watch_delete_seq) == 0x730, "discord cave watch delete offset");
static_assert(offsetof(dd_bridge_ctx, self_viewer_count) == 0x73c, "discord cave self viewers offset");
static_assert(offsetof(dd_bridge_ctx, self_update_seq) == 0x4c4, "discord cave self update seq offset");
static_assert(offsetof(dd_bridge_ctx, self_viewer_ids_seq) == 0x534, "discord cave self viewer ids seq offset");
static_assert(sizeof(dd_bridge_ctx) == 0x780, "discord cave watch block size");

static int g_dd_pid = 0;
static uint64_t g_dd_cave = 0;
static uint32_t g_dd_last_sc_seq = 0;
static uint32_t g_dd_last_ssu_seq = 0;
static uint32_t g_dd_last_watch_sc_seq = 0;
static uint32_t g_dd_last_watch_ssu_seq = 0;
static uint32_t g_dd_last_watch_delete_seq = 0;
static uint32_t g_dd_last_watch_update_seq = 0;
static uint32_t g_dd_last_self_viewers = 0;
static uint32_t g_dd_last_self_update_seq = 0;
static uint32_t g_dd_last_self_viewer_ids_seq = 0;

static int bridge_read(dd_bridge_ctx *out) {
    if (g_dd_pid <= 0 || g_dd_cave == 0) return -1;
    if (mdbg_copyout(g_dd_pid, (intptr_t)g_dd_cave, out, sizeof(*out)) != 0) return -1;
    if (memcmp(&out->magic, "DSCNGDD2", 8) != 0) return -1;
    return 0;
}

static int bridge_is_ready(void) {
    dd_bridge_ctx ctx;
    if (bridge_read(&ctx) != 0) return 0;
    return (ctx.gw_ws != 0);
}

static int bridge_send_json(const json &j) {
    if (g_dd_pid <= 0 || g_dd_cave == 0) return -1;
    std::string s = j.dump();
    if (s.size() == 0 || s.size() >= 511) return -1;

    /* Wait briefly if previous command is still queued */
    for (int i = 0; i < 40; i++) {
        uint32_t ready = 0;
        if (mdbg_copyout(g_dd_pid, (intptr_t)(g_dd_cave + offsetof(dd_bridge_ctx, cmd_ready)),
                         &ready, sizeof(ready)) != 0) return -1;
        if (ready == 0) break;
        usleep(10000);
    }

    /* Write cmd_json first, then {cmd_ready=1, cmd_len=len} in one brief PT_IO write */
    struct {
        uint32_t ready;
        uint32_t len;
        uint64_t reserved[2];
        char json[512];
    } pkt;
    memset(&pkt, 0, sizeof(pkt));
    pkt.ready = 1;
    pkt.len = (uint32_t)s.size();
    memcpy(pkt.json, s.data(), s.size());

    if (ps5_bridge_write(g_dd_pid, (uintptr_t)(g_dd_cave + offsetof(dd_bridge_ctx, cmd_ready)),
                         &pkt, sizeof(pkt)) != 0) {
        return -1;
    }
    return 0;
}

/* Tell the cave which stream key we are watching and clear its watch slots.
 * Called under g_mtx. */
static void bridge_set_watch_key_locked(const std::string &key) {
    if (g_dd_pid <= 0 || g_dd_cave == 0) return;
    const size_t base = offsetof(dd_bridge_ctx, watch_sc_seq);
    const size_t key_at = offsetof(dd_bridge_ctx, watch_key) - base;
    const size_t self_at = offsetof(dd_bridge_ctx, self_user_id) - base;
    const size_t total = sizeof(dd_bridge_ctx) - base;
    uint8_t *tail = (uint8_t *)calloc(1, total);
    if (!tail) return;
    if (!key.empty() && key_at < total) {
        size_t n = key.size();
        if (n > 127) n = 127;
        if (key_at + n > total) n = total - key_at;
        memcpy(tail + key_at, key.data(), n);
    }
    /* This helper is called for every watch.  Clear the watch/delete/update
     * slots but preserve self_user_id: its empty-id fallback would otherwise
     * make the cave classify every other user's STREAM_CREATE as our stream. */
    if (self_at + 32 <= total) {
        size_t n = strnlen(g_st.user_id, 31);
        memcpy(tail + self_at, g_st.user_id, n);
    }
    ps5_bridge_write(g_dd_pid, (uintptr_t)(g_dd_cave + base), tail, total);
    free(tail);
    g_dd_last_watch_sc_seq = 0;
    g_dd_last_watch_ssu_seq = 0;
    g_dd_last_watch_delete_seq = 0;
    g_dd_last_watch_update_seq = 0;
    g_dd_last_self_viewers = 0;
}

static void bridge_write_self_user_locked(const char *uid) {
    if (g_dd_pid <= 0 || g_dd_cave == 0) return;
    char buf[32];
    memset(buf, 0, sizeof(buf));
    if (uid && uid[0]) snprintf(buf, sizeof(buf), "%s", uid);
    ps5_bridge_write(g_dd_pid, (uintptr_t)(g_dd_cave + offsetof(dd_bridge_ctx, self_user_id)),
                     buf, sizeof(buf));
}

static std::string g_stream_key;
static std::string g_rtc_server_id;
static std::string g_rtc_channel_id;
static std::string g_stream_endpoint;
static std::string g_stream_token;
static int g_have_stream_create = 0;
static int g_have_stream_server = 0;

/* Active stream session */
static pthread_t g_stream_thr;
static int g_stream_thr_running = 0;
static std::atomic<int> g_stream_stop{0};
static std::atomic<int> g_stream_force_kf{0};
static std::atomic<int> g_no_game{0}; /* presence: no game in the foreground */
static std::atomic<int> g_want_paused{-1}; /* -1 = no change, 0 = resume, 1 = pause */
static std::atomic<int> g_home_stream{0}; /* user setting: stream the Home screen */
static std::atomic<int> g_voice_clips{0}; /* user setting: include voice chat in PS5 video clips */
static std::atomic<uint32_t> g_game_app{0};    /* app id of the running game, 0 = none */
static std::atomic<uint32_t> g_focused_app{0}; /* app id with focus, 0 = unknown */
static std::atomic<int> g_user_away{0};       /* PS5 user logged out (rest mode) */
static std::atomic<uint32_t> g_ctrl_app{0};    /* app id with controller focus, 0 = unknown */
static std::atomic<uint32_t> g_ctrl_seq{0};    /* bumped whenever g_ctrl_app changes */
static std::atomic<int> g_system_ui{-1};       /* -1 unknown, 0 not overlaid, 1 overlaid */
static std::atomic<int> g_system_ui_seen{0};   /* this payload has seen the system UI overlaid */
static std::atomic<uint64_t> g_system_ui_ms{0};/* last successful poll */

/* Capture the whole screen only when the system UI is in front: on Home (no
 * game, or the game in the background) and while the Control Center has the
 * controller. Otherwise the game-only source keeps notifications out. */
static int want_full_screen(void) {
    if (!g_home_stream.load()) return 0;
    if (g_no_game.load()) return 1;
    uint32_t game = g_game_app.load();
    if (!game) return 0;
    uint32_t focus = g_focused_app.load(), ctrl = g_ctrl_app.load();
    return (focus != 0 && focus != game) || (ctrl != 0 && ctrl != game);
}

/* ---- Stream Media Pump Context ---- */
struct media_ctx {
    stream_avcap_t *cap;
    stream_dave_t  *dave;
    stream_rtp_t   *rtp;
    uint32_t video_ssrc;
    uint32_t audio_ssrc;
    std::atomic<int> stop{0};
    std::atomic<int> video_dead{0};
    std::atomic<int> start_paused{0};
    /* cap was opened with stream_avcap_cfg_t.full_screen; flipped live on the
     * 1440p/4K source, which always captures the whole screen */
    std::atomic<int> full_screen{0};
};

static void *video_pump_thread(void *arg) {
    media_ctx *m = (media_ctx *)arg;
    const size_t raw_cap = 0x300000;
    const size_t enc_cap = 0x308000;
    uint8_t *raw = (uint8_t *)malloc(raw_cap);
    uint8_t *enc = (uint8_t *)malloc(enc_cap);
    if (!raw || !enc) {
        free(raw); free(enc);
        return NULL;
    }

    uint64_t t0_ms = now_ms();
    uint64_t stat_t = t0_ms;
    uint64_t stat_bytes = 0;
    uint32_t stat_frames = 0;
    /* 30 s summary, so a log shows whether video leaves the console and
     * whether the viewer asks for keyframes. */
    uint64_t sum_t = t0_ms, sum_bytes = 0;
    uint32_t sum_frames = 0, sum_kf = 0, sum_enc_fail = 0, sum_kf_req = 0, sum_send_fail = 0;
    int last_enc_rc = 0, last_send_errno = 0;
    pthread_mutex_lock(&g_mtx);
    uint64_t sum_audio0 = g_st.audio_packets;
    pthread_mutex_unlock(&g_mtx);
    uint64_t privacy_since = 0;
    int paused_sent = m->start_paused.exchange(0);

    slog("[video] pump started\n");
    while (!m->stop.load() && !g_stream_stop.load()) {
        if (g_stream_force_kf.exchange(0)) {
            stream_avcap_request_keyframe(m->cap);
        }
        uint64_t t_sum = now_ms();
        if (t_sum - sum_t >= 30000) {
            pthread_mutex_lock(&g_mtx);
            uint64_t audio_pkts = g_st.audio_packets;
            pthread_mutex_unlock(&g_mtx);
            slog("[video] last %llus: %u frames (%u key, %llu KB), %u encrypt failures (last rc %d), "
                 "%u send failures (last errno %d), %u keyframe requests; audio %llu packets\n",
                 (unsigned long long)((t_sum - sum_t) / 1000), sum_frames, sum_kf,
                 (unsigned long long)(sum_bytes / 1024), sum_enc_fail, last_enc_rc,
                 sum_send_fail, last_send_errno, sum_kf_req,
                 (unsigned long long)(audio_pkts - sum_audio0));
            stream_rtp_stats_t rs;
            stream_rtp_take_stats(m->rtp, &rs);
            slog("[video] rtp %llus: %u pkts (%u err, errno %d), rtcp %u (%u bad), "
                 "nack %u -> rtx %u (miss %u, throttled %u)\n",
                 (unsigned long long)((t_sum - sum_t) / 1000), rs.video_pkts,
                 rs.send_err, rs.last_errno, rs.rtcp_rx, rs.rtcp_decrypt_err,
                 rs.nack_rx, rs.rtx_tx, rs.rtx_miss, rs.rtx_throttled);
            sum_t = t_sum;
            sum_audio0 = audio_pkts;
            sum_bytes = 0;
            sum_frames = sum_kf = sum_enc_fail = sum_kf_req = sum_send_fail = 0;
            last_enc_rc = last_send_errno = 0;
        }

        int is_kf = 0;
        uint64_t pts_us = 0;
        int n = stream_avcap_read_video(m->cap, raw, raw_cap, &is_kf, &pts_us);
        /* The game-only source encodes the Home screen as black frames instead of
         * the privacy code, so drop frames and pause while presence sees no game. */
        int no_game = (n > 0 && g_no_game.load() && !m->full_screen);
        if (no_game) n = 0;
        if (n == 0) {
            /* Privacy-guarded / PS5 Home screen (0x8195000e): auto-pause after 500ms */
            uint64_t t_now = now_ms();
            if (privacy_since == 0) privacy_since = t_now;
            if (!paused_sent && (t_now - privacy_since >= 500)) {
                paused_sent = 1;
                g_want_paused.store(1);
                pthread_mutex_lock(&g_mtx);
                g_st.paused = 1;
                g_st.live_fps = 0;
                g_st.live_video_kbps = 0;
                pthread_mutex_unlock(&g_mtx);
                slog("[video] Home/privacy screen -> OP 22 STREAM_SET_PAUSED (paused=true)\n");
            }
            if (!no_game) usleep(33000);
            continue;
        }
        if (n < 0) {
            slog("[video] ReadVideo ended (%#x) — pausing stream until a game resumes\n", n);
            m->video_dead.store(1);
            break;
        }

        privacy_since = 0;
        if (paused_sent) {
            paused_sent = 0;
            g_want_paused.store(0);
            pthread_mutex_lock(&g_mtx);
            g_st.paused = 0;
            pthread_mutex_unlock(&g_mtx);
            stream_avcap_request_keyframe(m->cap);
            slog("[video] Game resumed -> OP 22 STREAM_SET_PAUSED (paused=false) + keyframe\n");
        }

        size_t out_len = 0;
        int drc = stream_dave_encrypt(m->dave, 1, m->video_ssrc,
                                      raw, (size_t)n, enc, enc_cap, &out_len);
        if (drc != 0 || out_len == 0) {
            sum_enc_fail++;
            last_enc_rc = drc;
            continue;
        }

        uint64_t t_now = now_ms();
        uint32_t rtp_ts = (uint32_t)((t_now - t0_ms) * 90ULL);
        if (stream_rtp_send_h264(m->rtp, enc, out_len, rtp_ts) < 0) {
            sum_send_fail++;
            last_send_errno = errno;
        }

        if (stream_rtp_poll_rtcp(m->rtp)) {
            if (sum_kf_req++ == 0) slog("[video] RTCP PLI/FIR -> RequestKeyFrame\n");
            stream_avcap_request_keyframe(m->cap);
        }

        stat_bytes += out_len;
        stat_frames++;
        sum_bytes += out_len;
        sum_frames++;
        if (is_kf) sum_kf++;

        pthread_mutex_lock(&g_mtx);
        g_st.video_frames++;
        if (is_kf) g_st.video_keyframes++;
        g_st.video_bytes += out_len;
        g_st.dave_version = stream_dave_active_version(m->dave);
        if (t_now - stat_t >= 1000) {
            uint64_t dt = t_now - stat_t;
            g_st.live_video_kbps = (uint32_t)((stat_bytes * 8ULL) / dt);
            g_st.live_fps = (uint32_t)((stat_frames * 1000ULL) / dt);
            stat_t = t_now;
            stat_bytes = 0;
            stat_frames = 0;
        }
        pthread_mutex_unlock(&g_mtx);
    }

    slog("[video] pump stopped\n");
    free(raw);
    free(enc);
    return NULL;
}

static void *audio_pump_thread(void *arg) {
    media_ctx *m = (media_ctx *)arg;
    uint8_t opus[1276];
    uint8_t enc[1500];
    uint32_t rtp_ts = 0;

    slog("[audio] pump started\n");
    while (!m->stop.load() && !g_stream_stop.load()) {
        if (!stream_avcap_ensure_audio(m->cap)) {
            /* No game yet (Home screen): retry every 2 s until one starts */
            for (int i = 0; i < 20 && !m->stop.load() && !g_stream_stop.load(); i++) usleep(100000);
            continue;
        }
        int n = stream_avcap_read_audio_opus(m->cap, opus, sizeof(opus));
        if (n < 0) {
            slog("[audio] ReadAudio/Opus ended (%d)\n", n);
            break;
        }
        if (n == 0) continue;

        size_t out_len = 0;
        int drc = stream_dave_encrypt(m->dave, 0, m->audio_ssrc,
                                      opus, (size_t)n, enc, sizeof(enc), &out_len);
        if (drc == 0 && out_len > 0) {
            stream_rtp_send_opus(m->rtp, enc, out_len, rtp_ts);
            pthread_mutex_lock(&g_mtx);
            g_st.audio_packets++;
            g_st.audio_bytes += out_len;
            pthread_mutex_unlock(&g_mtx);
        }
        rtp_ts += 960;
    }

    slog("[audio] pump stopped\n");
    return NULL;
}

static void ws_send_json(stream_ws_t *ws, const json &j) {
    if (!ws) return;
    std::string s = j.dump();
    stream_ws_send_text(ws, s.c_str(), s.size());
}

static void ws_send_dave_bin(stream_ws_t *ws, uint8_t op, const uint8_t *payload, size_t len) {
    if (!ws) return;
    std::vector<uint8_t> buf(1 + len);
    buf[0] = op;
    if (len > 0 && payload) memcpy(buf.data() + 1, payload, len);
    stream_ws_send_binary(ws, buf.data(), buf.size());
}

/* ---- Stream Voice Gateway v8 Session Thread ---- */
static void *stream_session_thread(void *arg) {
    (void)arg;
    std::string endpoint, token, server_id, channel_id, self_uid, sess_id;
    stream_avcap_cfg_t cfg;

    pthread_mutex_lock(&g_mtx);
    endpoint   = g_stream_endpoint;
    token      = g_stream_token;
    server_id  = g_rtc_server_id;
    channel_id = g_rtc_channel_id;
    self_uid   = g_st.user_id;
    sess_id    = g_use_bridge ? g_voice_session_id : g_session_id;
    cfg        = g_req_cfg;
    pthread_mutex_unlock(&g_mtx);

    /* Discord's STREAM_SERVER_UPDATE endpoint is host[:port][/path]. The path is
     * part of the stream server URL, so keep it: dropping it makes the server
     * answer 404 and the live never starts. */
    std::string host = endpoint;
    uint16_t port = 443;
    std::string path = "/";
    auto slash = host.find('/');
    std::string authority = host.substr(0, slash);
    if (slash != std::string::npos) path = host.substr(slash);
    auto colon = authority.rfind(':');
    if (colon != std::string::npos) {
        port = (uint16_t)atoi(authority.c_str() + colon + 1);
        host = authority.substr(0, colon);
    } else {
        host = authority;
    }
    if (path.empty() || path.back() != '/') path += '/';
    path += "?v=8";

    slog("[stream] connecting to wss://%s:%u%s (server_id=%s chan=%s)\n",
         host.c_str(), (unsigned)port, path.c_str(), server_id.c_str(), channel_id.c_str());

    stream_ws_t *vws = stream_ws_connect(host.c_str(), port, path.c_str());
    if (!vws) {
        pthread_mutex_lock(&g_mtx);
        g_st.state = STREAM_STATE_ERROR;
        snprintf(g_st.last_error, sizeof(g_st.last_error), "Stream Voice WS connect failed");
        g_stream_thr_running = 0;
        pthread_mutex_unlock(&g_mtx);
        return NULL;
    }

    stream_dave_t *dave = stream_dave_create();
    stream_rtp_t *rtp = NULL;
    stream_avcap_t *cap = NULL;
    media_ctx mctx;
    pthread_t v_thr = 0, a_thr = 0;
    int pumps_started = 0;
    int cap_paused_for_game = 0;
    uint64_t next_reopen_ms = 0;

    uint32_t audio_ssrc = 0, video_ssrc = 0, rtx_ssrc = 0;
    uint64_t hb_interval = 15000;
    uint64_t last_hb = now_ms();
    int64_t seq_ack = -1;

    /* A Go Live stream's MLS group is its media-session snowflake, which is
     * rtc_server_id - 1.  rtc_channel_id is the RTC channel, not the DAVE
     * group (using it makes peers reject the MLS Welcome). */
    uint64_t dave_group_id = 0;
    if (!server_id.empty()) {
        dave_group_id = strtoull(server_id.c_str(), NULL, 10) - 1ULL;
    } else if (!channel_id.empty()) {
        dave_group_id = strtoull(channel_id.c_str(), NULL, 10);
    }

    /* Send Voice OP 0 IDENTIFY */
    json ident = {
        {"op", 0},
        {"d", {
            {"server_id", server_id},
            {"user_id", self_uid},
            {"session_id", sess_id},
            {"token", token},
            {"video", true},
            {"streams", json::array({
                {{"type", "video"}, {"rid", "100"}, {"quality", 100}}
            })},
            {"max_dave_protocol_version", 1}
        }}
    };
    ws_send_json(vws, ident);

    uint16_t ws_close_code = 0;
    int voice_ws_dropped = 0;
    uint64_t live_start_ms = 0;
    while (!g_stream_stop.load() && !g_quit.load()) {
        if (pumps_started && live_start_ms == 0) live_start_ms = now_ms();
        uint64_t t = now_ms();
        if (hb_interval > 0 && t - last_hb >= hb_interval) {
            json hb = {
                {"op", 3},
                {"d", {{"t", (uint64_t)time(NULL) * 1000ULL}, {"seq_ack", seq_ack}}}
            };
            ws_send_json(vws, hb);
            last_hb = t;
        }

        /* Handle game closed (ReadVideo 0x81950009): pause on Discord & poll for next game */
        if (pumps_started && mctx.video_dead.load()) {
            mctx.stop.store(1);
            if (v_thr) { pthread_join(v_thr, NULL); v_thr = 0; }
            if (a_thr) { pthread_join(a_thr, NULL); a_thr = 0; }
            if (cap) { stream_avcap_close(cap); cap = NULL; }
            pumps_started = 0;
            cap_paused_for_game = 1;
            next_reopen_ms = t + 1500;
            int already_paused = 0;
            pthread_mutex_lock(&g_mtx);
            already_paused = g_st.paused;
            g_st.paused = 1;
            g_st.live_fps = 0;
            g_st.live_video_kbps = 0;
            pthread_mutex_unlock(&g_mtx);
            if (!already_paused) {
                g_want_paused.store(1);
                slog("[stream] Game closed -> OP 22 STREAM_SET_PAUSED (paused=true), waiting for game\n");
            }
        } else if (pumps_started && mctx.full_screen.load() != want_full_screen() && cfg.height >= 1440) {
            /* The 1440p/4K (Remote Play) source always captures the whole screen, Home
             * included; the pump only drops frames while no game runs unless Home
             * streaming is on. Flip that instead of reopening the capture, which costs
             * a cut, the PS5 capture notification and a new resource request. */
            int fs = want_full_screen();
            mctx.full_screen.store(fs);
            slog("[stream] %s Home frames on the 1440p/4K source (no reopen)\n", fs ? "keeping" : "dropping");
        } else if (pumps_started && mctx.full_screen.load() != want_full_screen()) {
            /* Entered or left Home with Home streaming on: reopen on the other source. */
            mctx.stop.store(1);
            if (v_thr) { pthread_join(v_thr, NULL); v_thr = 0; }
            if (a_thr) { pthread_join(a_thr, NULL); a_thr = 0; }
            if (cap) { stream_avcap_close(cap); cap = NULL; }
            pumps_started = 0;
            cap_paused_for_game = 1;
            next_reopen_ms = t;
            slog("[stream] switching capture to %s source\n", want_full_screen() ? "full-screen (Home)" : "game-only");
        }
        if (!pumps_started && cap_paused_for_game && t >= next_reopen_ms) {
            next_reopen_ms = t + 1500;
            cfg.full_screen = (uint32_t)want_full_screen();
            cap = stream_avcap_open(&cfg);
            if (cap) {
                mctx.cap = cap;
                mctx.full_screen = (int)cfg.full_screen;
                mctx.stop.store(0);
                mctx.video_dead.store(0);
                /* Keep stream paused until video_pump_thread receives the first real frame */
                mctx.start_paused.store(1);
                pthread_create(&v_thr, NULL, video_pump_thread, &mctx);
                pthread_create(&a_thr, NULL, audio_pump_thread, &mctx);
                pumps_started = 1;
                cap_paused_for_game = 0;
            }
        }

        uint8_t op_ws = 0;
        uint8_t *buf = NULL;
        size_t len = 0;
        uint16_t close_code = 0;
        int rr = stream_ws_recv(vws, 100, &op_ws, &buf, &len, &close_code);
        if (rr < 0) {
            slog("[stream] Voice WS closed (code=%u)\n", (unsigned)close_code);
            ws_close_code = close_code;
            voice_ws_dropped = 1;
            break;
        }
        if (rr == 0) continue;

        if (op_ws == WS_OP_BINARY && len >= 3) {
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
                    ws_send_dave_bin(vws, 28, cw, cw_len);
                    free(cw);
                }
            } else if (vop == 29 || vop == 30) {
                uint16_t tid = 0;
                int send_ready = 0, invalid = 0;
                if (vop == 29) stream_dave_on_commit(dave, payload, plen, &tid, &send_ready, &invalid);
                else           stream_dave_on_welcome(dave, payload, plen, &tid, &send_ready, &invalid);
                if (invalid) {
                    ws_send_json(vws, {{"op", 31}, {"d", {{"transition_id", tid}}}});
                    uint8_t *kp = NULL; size_t kp_len = 0;
                    stream_dave_init(dave, 1, dave_group_id, self_uid.c_str(),
                                     video_ssrc, audio_ssrc, &kp, &kp_len);
                    if (kp && kp_len > 0) { ws_send_dave_bin(vws, 26, kp, kp_len); free(kp); }
                } else if (send_ready) {
                    ws_send_json(vws, {{"op", 23}, {"d", {{"transition_id", tid}}}});
                } else if (tid == 0) {
                    g_stream_force_kf.store(1);
                }
            }
        } else if (op_ws == WS_OP_TEXT) {
            json msg = json::parse((const char *)buf, (const char *)buf + len, nullptr, false);
            if (!msg.is_discarded() && msg.contains("op")) {
                int vop = msg["op"].get<int>();
                if (msg.contains("seq") && msg["seq"].is_number_integer()) {
                    seq_ack = msg["seq"].get<int64_t>();
                }
                const json &d = msg.contains("d") ? msg["d"] : json::object();

                if (vop == 8) { /* HELLO */
                    if (d.contains("heartbeat_interval"))
                        hb_interval = (uint64_t)d["heartbeat_interval"].get<double>();
                    slog("[stream] Voice HELLO hb=%llu ms\n", (unsigned long long)hb_interval);
                } else if (vop == 2) { /* READY */
                    std::string sfu_ip = d.value("ip", "");
                    uint16_t sfu_port = (uint16_t)d.value("port", 0);
                    audio_ssrc = d.value("ssrc", 0u);
                    if (d.contains("streams") && d["streams"].is_array() && !d["streams"].empty()) {
                        video_ssrc = d["streams"][0].value("ssrc", audio_ssrc + 1);
                        rtx_ssrc   = d["streams"][0].value("rtx_ssrc", video_ssrc + 1);
                    } else {
                        video_ssrc = audio_ssrc + 1;
                        rtx_ssrc   = audio_ssrc + 2;
                    }
                    slog("[stream] Voice READY sfu=%s:%u a_ssrc=%u v_ssrc=%u rtx=%u\n",
                         sfu_ip.c_str(), (unsigned)sfu_port, audio_ssrc, video_ssrc, rtx_ssrc);

                    rtp = stream_rtp_open(sfu_ip.c_str(), sfu_port, video_ssrc, audio_ssrc, rtx_ssrc);
                    char my_ip[64] = {0};
                    uint16_t my_port = 0;
                    if (!rtp || stream_rtp_ip_discovery(rtp, audio_ssrc, my_ip, &my_port) != 0) {
                        pthread_mutex_lock(&g_mtx);
                        g_st.state = STREAM_STATE_ERROR;
                        snprintf(g_st.last_error, sizeof(g_st.last_error), "UDP IP discovery failed");
                        pthread_mutex_unlock(&g_mtx);
                        free(buf);
                        break;
                    }

                    /* OP 1 SELECT_PROTOCOL */
                    json sp = {
                        {"op", 1},
                        {"d", {
                            {"protocol", "udp"},
                            {"data", {
                                {"address", my_ip},
                                {"port", my_port},
                                {"mode", "aead_aes256_gcm_rtpsize"}
                            }},
                            {"codecs", json::array({
                                {{"name", "opus"}, {"type", "audio"}, {"priority", 1000}, {"payload_type", 120}},
                                {{"name", "H264"}, {"type", "video"}, {"priority", 1000}, {"payload_type", 103},
                                 {"rtx_payload_type", 104}, {"encode", true}, {"decode", true}}
                            })}
                        }}
                    };
                    ws_send_json(vws, sp);
                } else if (vop == 4) { /* SESSION_DESCRIPTION */
                    uint16_t dave_ver = (uint16_t)d.value("dave_protocol_version", 0);
                    slog("[stream] SESSION_DESCRIPTION mode=%s dave_v=%u\n",
                         d.value("mode", "?").c_str(), (unsigned)dave_ver);

                    if (d.contains("secret_key") && d["secret_key"].is_array() && d["secret_key"].size() == 32) {
                        uint8_t sk[32];
                        for (int i = 0; i < 32; i++) sk[i] = (uint8_t)d["secret_key"][i].get<int>();
                        stream_rtp_set_key(rtp, sk);
                    }

                    uint8_t *kp = NULL;
                    size_t kp_len = 0;
                    stream_dave_init(dave, dave_ver, dave_group_id, self_uid.c_str(),
                                     video_ssrc, audio_ssrc, &kp, &kp_len);
                    if (kp && kp_len > 0) {
                        ws_send_dave_bin(vws, 26, kp, kp_len);
                        free(kp);
                    }

                    /* OP 5 SPEAKING (SOUNDSHARE = 2) */
                    ws_send_json(vws, {
                        {"op", 5},
                        {"d", {{"speaking", 2}, {"delay", 0}, {"ssrc", audio_ssrc}}}
                    });

                    /* OP 12 VIDEO */
                    ws_send_json(vws, {
                        {"op", 12},
                        {"d", {
                            {"audio_ssrc", audio_ssrc},
                            {"video_ssrc", video_ssrc},
                            {"rtx_ssrc", rtx_ssrc},
                            {"streams", json::array({
                                {
                                    {"type", "video"},
                                    {"rid", "100"},
                                    {"ssrc", video_ssrc},
                                    {"active", true},
                                    {"quality", 100},
                                    {"rtx_ssrc", rtx_ssrc},
                                    {"max_bitrate", (int)cfg.bitrate},
                                    {"max_framerate", (int)cfg.fps},
                                    {"max_resolution", {
                                        {"type", "fixed"},
                                        {"width", (int)cfg.width},
                                        {"height", (int)cfg.height}
                                    }}
                                }
                            })}
                        }}
                    });

                    /* Start Avcap2 HW capture & pumps! */
                    if (!pumps_started) {
                        cfg.full_screen = (uint32_t)want_full_screen();
                        cap = stream_avcap_open(&cfg);
                        if (!cap) {
                            pthread_mutex_lock(&g_mtx);
                            g_st.state = STREAM_STATE_ERROR;
                            snprintf(g_st.last_error, sizeof(g_st.last_error), "Avcap2 open failed (is a game open?)");
                            pthread_mutex_unlock(&g_mtx);
                            free(buf);
                            break;
                        }
                        mctx.cap = cap;
                        mctx.full_screen = (int)cfg.full_screen;
                        mctx.dave = dave;
                        mctx.rtp = rtp;
                        mctx.video_ssrc = video_ssrc;
                        mctx.audio_ssrc = audio_ssrc;
                        mctx.stop.store(0);
                        mctx.video_dead.store(0);

                        pthread_create(&v_thr, NULL, video_pump_thread, &mctx);
                        pthread_create(&a_thr, NULL, audio_pump_thread, &mctx);
                        pumps_started = 1;

                        pthread_mutex_lock(&g_mtx);
                        g_st.state = STREAM_STATE_LIVE;
                        g_st.last_error[0] = '\0';
                        g_st.width = cfg.width;
                        g_st.height = cfg.height;
                        g_st.fps = cfg.fps;
                        g_st.bitrate = cfg.bitrate;
                        pthread_mutex_unlock(&g_mtx);
                        slog("[stream] === GO LIVE ACTIVE (%ux%u@%u %u bps) ===\n",
                             cfg.width, cfg.height, cfg.fps, cfg.bitrate);
                        stream_sfx_play(STREAM_SFX_STREAM_START);
                    }
                } else if (vop == 11) { /* CLIENTS_CONNECT */
                    if (d.contains("user_ids") && d["user_ids"].is_array()) {
                        for (auto &u : d["user_ids"]) {
                            if (u.is_string()) stream_dave_add_user(dave, u.get<std::string>().c_str());
                        }
                        g_stream_force_kf.store(1);
                    }
                } else if (vop == 13) { /* CLIENT_DISCONNECT */
                    if (d.contains("user_id") && d["user_id"].is_string()) {
                        stream_dave_remove_user(dave, d["user_id"].get<std::string>().c_str());
                    }
                } else if (vop == 21) { /* DAVE_PREPARE_TRANSITION */
                    uint16_t tid = (uint16_t)d.value("transition_id", 0);
                    uint16_t pv  = (uint16_t)d.value("protocol_version", 0);
                    if (stream_dave_prepare_transition(dave, tid, pv)) {
                        ws_send_json(vws, {{"op", 23}, {"d", {{"transition_id", tid}}}});
                    } else if (tid == 0) {
                        /* Applied immediately: viewers need an IDR under the new keys. */
                        g_stream_force_kf.store(1);
                    }
                } else if (vop == 22) { /* DAVE_EXECUTE_TRANSITION */
                    uint16_t tid = (uint16_t)d.value("transition_id", 0);
                    stream_dave_execute_transition(dave, tid);
                    g_stream_force_kf.store(1);
                } else if (vop == 24) { /* DAVE_PREPARE_EPOCH */
                    uint16_t ep = (uint16_t)d.value("epoch", 0);
                    uint16_t pv = (uint16_t)d.value("protocol_version", 0);
                    uint8_t *kp = NULL; size_t kp_len = 0;
                    stream_dave_prepare_epoch(dave, ep, pv, &kp, &kp_len);
                    if (kp && kp_len > 0) {
                        ws_send_dave_bin(vws, 26, kp, kp_len);
                        free(kp);
                    }
                }
            }
        }
        free(buf);
    }

    /* Teardown */
    mctx.stop.store(1);
    if (pumps_started) {
        if (v_thr) pthread_join(v_thr, NULL);
        if (a_thr) pthread_join(a_thr, NULL);
    }
    if (cap) stream_avcap_close(cap);
    if (rtp) stream_rtp_close(rtp);
    if (dave) stream_dave_destroy(dave);
    stream_ws_close(vws);

    pthread_mutex_lock(&g_mtx);
    if (live_start_ms > 0 && now_ms() - live_start_ms >= 30000) g_stream_retry_cnt = 0;
    int auto_reconn = (voice_ws_dropped && (pumps_started || cap_paused_for_game) &&
                       !g_stream_stop.load() && !g_quit.load() &&
                       g_st.in_voice && g_stream_retry_cnt < 5 &&
                       (ws_close_code == 0 || ws_close_code == 1001 || ws_close_code == 1006 || ws_close_code == 4015));
    if (auto_reconn) {
        g_stream_retry_cnt++;
        g_want_stream = 1;
        g_stream_not_before_ms = now_ms() + 1000;
        g_st.state = STREAM_STATE_CONNECTING;
        slog("[stream] Voice WS dropped (code=%u) — auto-reconnecting stream (%d/5)\n",
             (unsigned)ws_close_code, g_stream_retry_cnt);
    } else if (g_st.state != STREAM_STATE_ERROR) {
        g_st.state = STREAM_STATE_IDLE;
    }
    g_st.paused = 0;
    g_st.live_fps = 0;
    g_st.live_video_kbps = 0;
    g_st.dave_version = 0;
    g_stream_thr_running = 0;
    pthread_mutex_unlock(&g_mtx);

    slog("[stream] session thread exited\n");
    return NULL;
}

/* ---- Main Discord Gateway v10 Thread ---- */
struct cached_vc {
    std::string id;
    std::string name;
    std::string cat_name;
    int cat_pos;
    int pos;
};

struct cached_guild {
    std::string id;
    std::string name;
    std::vector<cached_vc> channels;
};

struct cached_dm {
    std::string id;
    int type; /* 1 = DM, 3 = group DM */
    std::string name;
};

static std::vector<cached_guild> g_guilds;
static std::vector<cached_dm> g_dms;
static uint32_t    g_vc_cmd_seq = 0;
static uint64_t    g_vc_last_poll_ms = 0;
static std::string g_vc_cmd_action;
static std::string g_vc_cmd_guild;
static std::string g_vc_cmd_channel;

struct chat_toast {
    std::string id;
    std::string author;
    std::string avatar;
    std::string text;
    int dm;
    uint64_t ts_ms;
};
static std::vector<chat_toast> g_chat_toasts;

static void push_chat_toast(const json &d) {
    if (!d.is_object()) return;
    std::string cid = d.value("channel_id", "");
    int has_guild = (d.contains("guild_id") && d["guild_id"].is_string() &&
                     !d["guild_id"].get<std::string>().empty()) ? 1 : 0;
    int is_dm = !has_guild;

    std::string author_id, author_name, avatar_url;
    if (d.contains("author") && d["author"].is_object()) {
        const auto &a = d["author"];
        if (a.contains("id") && a["id"].is_string()) author_id = a["id"].get<std::string>();
        if (a.contains("global_name") && a["global_name"].is_string() && !a["global_name"].get<std::string>().empty())
            author_name = a["global_name"].get<std::string>();
        else if (a.contains("username") && a["username"].is_string())
            author_name = a["username"].get<std::string>();
        if (a.contains("avatar") && a["avatar"].is_string() && !a["avatar"].get<std::string>().empty() && !author_id.empty()) {
            avatar_url = "https://cdn.discordapp.com/avatars/" + author_id + "/" +
                         a["avatar"].get<std::string>() + ".png?size=64";
        }
    }
    if (d.contains("member") && d["member"].is_object()) {
        const auto &m = d["member"];
        if (m.contains("nick") && m["nick"].is_string() && !m["nick"].get<std::string>().empty())
            author_name = m["nick"].get<std::string>();
    }
    if (author_name.empty()) author_name = "Discord";

    std::string text = (d.contains("content") && d["content"].is_string()) ? d["content"].get<std::string>() : "";
    if (text.empty()) {
        if (d.contains("attachments") && d["attachments"].is_array() && !d["attachments"].empty())
            text = "[Attachment]";
        else if (d.contains("sticker_items") && d["sticker_items"].is_array() && !d["sticker_items"].empty())
            text = "[Sticker]";
        else if (d.contains("embeds") && d["embeds"].is_array() && !d["embeds"].empty())
            text = "[Embed]";
        else
            return;
    }
    for (char &c : text) {
        if (c == '\r' || c == '\n' || c == '\t') c = ' ';
    }
    if (text.size() > 110) {
        size_t cut = 107;
        while (cut > 0 && ((unsigned char)text[cut] & 0xC0) == 0x80) cut--;
        text.resize(cut);
        text += "...";
    }

    uint64_t now = now_ms();
    pthread_mutex_lock(&g_mtx);
    int is_self = (!author_id.empty() && g_st.user_id[0] && author_id == g_st.user_id);
    int is_vc_chat = (!cid.empty() && g_st.in_voice && g_st.channel_id[0] && cid == g_st.channel_id);
    if (!is_self && (is_dm || is_vc_chat)) {
        chat_toast t;
        t.id = d.value("id", "");
        t.author = author_name;
        t.avatar = avatar_url;
        t.text = text;
        t.dm = is_dm;
        t.ts_ms = now;
        g_chat_toasts.push_back(std::move(t));
        while (g_chat_toasts.size() > 3) g_chat_toasts.erase(g_chat_toasts.begin());
    }
    pthread_mutex_unlock(&g_mtx);
}

static bool parse_guild_channels(const json &g, cached_guild &out) {
    if (!g.is_object()) return false;
    out.id = g.value("id", "");
    const json *props = (g.contains("properties") && g["properties"].is_object()) ? &g["properties"] : &g;
    out.name = props->value("name", "");
    if (out.id.empty() || out.name.empty()) return false;

    std::map<std::string, std::pair<std::string, int>> cats;
    if (g.contains("channels") && g["channels"].is_array()) {
        for (const auto &ch : g["channels"]) {
            if (!ch.is_object()) continue;
            if (ch.value("type", -1) == 4) {
                std::string cid = ch.value("id", "");
                if (!cid.empty()) cats[cid] = {ch.value("name", ""), ch.value("position", 0)};
            }
        }
        for (const auto &ch : g["channels"]) {
            if (!ch.is_object()) continue;
            int ty = ch.value("type", -1);
            if (ty != 2 && ty != 13) continue; /* GUILD_VOICE or GUILD_STAGE_VOICE */
            cached_vc vc;
            vc.id = ch.value("id", "");
            vc.name = ch.value("name", "");
            vc.pos = ch.value("position", 0);
            vc.cat_pos = -1; /* uncategorized first, matching Discord */
            if (ch.contains("parent_id") && ch["parent_id"].is_string()) {
                auto it = cats.find(ch["parent_id"].get<std::string>());
                if (it != cats.end()) {
                    vc.cat_name = it->second.first;
                    vc.cat_pos = it->second.second;
                }
            }
            if (!vc.id.empty() && !vc.name.empty()) out.channels.push_back(std::move(vc));
        }
    }
    if (out.channels.empty()) return false;
    std::sort(out.channels.begin(), out.channels.end(), [](const cached_vc &a, const cached_vc &b) {
        if (a.cat_pos != b.cat_pos) return a.cat_pos < b.cat_pos;
        if (a.pos != b.pos) return a.pos < b.pos;
        return a.id < b.id;
    });
    return true;
}

static void cache_guilds_from_ready(const json &d) {
    if (!d.contains("guilds") || !d["guilds"].is_array()) return;
    std::vector<cached_guild> list;
    for (const auto &g : d["guilds"]) {
        cached_guild cg;
        if (parse_guild_channels(g, cg)) list.push_back(std::move(cg));
    }
    pthread_mutex_lock(&g_mtx);
    g_guilds = std::move(list);
    pthread_mutex_unlock(&g_mtx);
}

static void cache_single_guild(const json &g) {
    cached_guild cg;
    if (!parse_guild_channels(g, cg)) return;
    pthread_mutex_lock(&g_mtx);
    bool found = false;
    for (auto &ex : g_guilds) {
        if (ex.id == cg.id) { ex = std::move(cg); found = true; break; }
    }
    if (!found) g_guilds.push_back(std::move(cg));
    pthread_mutex_unlock(&g_mtx);
}

static std::string dm_user_name(const json &u) {
    if (!u.is_object()) return "";
    if (u.contains("global_name") && u["global_name"].is_string()) {
        std::string n = u["global_name"].get<std::string>();
        if (!n.empty()) return n;
    }
    if (u.contains("username") && u["username"].is_string()) {
        std::string n = u["username"].get<std::string>();
        if (!n.empty()) return n;
    }
    return "";
}

static bool parse_private_channel(const json &ch, const std::string &self_id,
                                  cached_dm &out) {
    if (!ch.is_object()) return false;
    int type = ch.value("type", 0);
    if (type != 1 && type != 3) return false; /* DM or GROUP_DM */
    std::string id = ch.value("id", "");
    if (id.empty()) return false;
    out.id = id;
    out.type = type;

    std::string name;
    if (ch.contains("name") && ch["name"].is_string()) name = ch["name"].get<std::string>();
    std::vector<std::string> names;
    if (ch.contains("recipients") && ch["recipients"].is_array()) {
        for (const auto &u : ch["recipients"]) {
            if (!u.is_object()) continue;
            std::string uid = u.value("id", "");
            if (!self_id.empty() && uid == self_id) continue;
            std::string n = dm_user_name(u);
            if (!n.empty()) names.push_back(n);
        }
    }
    if (type == 3) {
        if (name.empty() && !names.empty()) {
            for (size_t i = 0; i < names.size() && i < 4; ++i) {
                if (i) name += ", ";
                name += names[i];
            }
            if (names.size() > 4) name += " +" + std::to_string(names.size() - 4);
        }
        if (name.empty()) name = "Group call";
    } else {
        if (name.empty() && !names.empty()) name = names[0];
        if (name.empty()) name = "Direct message";
    }
    out.name = name;
    return true;
}

static void cache_private_channels(const json &arr, const std::string &self_id,
                                   bool replace) {
    if (!arr.is_array()) return;
    std::vector<cached_dm> list;
    for (const auto &ch : arr) {
        cached_dm dm;
        if (parse_private_channel(ch, self_id, dm)) list.push_back(std::move(dm));
    }
    pthread_mutex_lock(&g_mtx);
    if (replace) {
        g_dms = std::move(list);
    } else {
        for (auto &dm : list) {
            bool found = false;
            for (auto &ex : g_dms) {
                if (ex.id == dm.id) { ex = dm; found = true; break; }
            }
            if (!found) g_dms.push_back(dm);
        }
    }
    pthread_mutex_unlock(&g_mtx);
}

static void cache_private_channels_from_ready(const json &d, const std::string &self_id) {
    if (!d.contains("private_channels") || !d["private_channels"].is_array()) return;
    cache_private_channels(d["private_channels"], self_id, true);
}

static int discord_api_get(const char *path, char **out, size_t max_body) {
    if (out) *out = nullptr;
    std::string token;
    pthread_mutex_lock(&g_mtx);
    token = g_token;
    pthread_mutex_unlock(&g_mtx);
    if (token.empty()) return -1;
    std::string hdrs = "Accept: application/json\r\n"
                       "Origin: https://discord.com\r\n"
                       "Referer: https://discord.com/channels/@me\r\n" +
                       std::string(dng_ident_rest_headers()) +
                       "Authorization: " + token + "\r\n";
    return stream_https_request("discord.com", "GET", path, hdrs.c_str(), "",
                                out, max_body);
}

static void refresh_private_channels_from_rest(void) {
    std::string self_id;
    pthread_mutex_lock(&g_mtx);
    self_id = g_st.user_id;
    pthread_mutex_unlock(&g_mtx);
    char *body = NULL;
    int st = discord_api_get("/api/v9/users/@me/channels", &body, 2u * 1024u * 1024u);
    if (st == 200 && body) {
        json j = json::parse(body, nullptr, false);
        if (j.is_array()) cache_private_channels(j, self_id, true);
    }
    free(body);
}

static void refresh_guilds_from_rest(void) {
    char *body = NULL;
    int st = discord_api_get("/api/v9/users/@me/guilds", &body, 1024u * 1024u);
    if (st != 200 || !body) { free(body); return; }
    json gj = json::parse(body, nullptr, false);
    free(body);
    if (!gj.is_array()) return;

    std::vector<cached_guild> list;
    for (const auto &g : gj) {
        if (!g.is_object()) continue;
        std::string id = g.value("id", "");
        std::string name = g.value("name", "");
        if (id.empty() || name.empty()) continue;
        std::string path = "/api/v9/guilds/" + id + "/channels";
        char *chbody = NULL;
        int cst = discord_api_get(path.c_str(), &chbody, 1024u * 1024u);
        if (cst != 200 || !chbody) { free(chbody); continue; }
        json chans = json::parse(chbody, nullptr, false);
        free(chbody);
        if (!chans.is_array()) continue;
        json gg = {
            {"id", id},
            {"name", name},
            {"channels", std::move(chans)}
        };
        cached_guild cg;
        if (parse_guild_channels(gg, cg)) list.push_back(std::move(cg));
    }
    pthread_mutex_lock(&g_mtx);
    g_guilds = std::move(list);
    pthread_mutex_unlock(&g_mtx);
}

/* Finds the user's own voice state in d.guilds[].voice_states (READY or
 * READY_SUPPLEMENTAL). Returns true and fills the IDs when found. */
static bool find_self_voice(const json &d, const std::string &uid,
                            std::string &gid, std::string &cid, std::string &vsid) {
    if (uid.empty() || !d.contains("guilds") || !d["guilds"].is_array()) return false;
    for (const auto &g : d["guilds"]) {
        if (!g.is_object() || !g.contains("voice_states") || !g["voice_states"].is_array()) continue;
        for (const auto &vs : g["voice_states"]) {
            if (vs.value("user_id", "") == uid &&
                vs.contains("channel_id") && vs["channel_id"].is_string()) {
                gid = g.value("id", "");
                cid = vs["channel_id"].get<std::string>();
                vsid = vs.value("session_id", "");
                return true;
            }
        }
    }
    return false;
}

/* Sleep up to ms, waking early on shutdown. */
static void gw_sleep(uint64_t ms) {
    for (uint64_t t = 0; t < ms && !g_quit.load(); t += 100) usleep(100000);
}

static uint64_t rand_ms(uint64_t lo, uint64_t hi) {
    return lo + (uint64_t)random() % (hi - lo + 1);
}

/* Reconnects RESUME the existing session like the official clients, instead of
 * opening a new session with IDENTIFY each time. A fresh IDENTIFY only happens
 * at startup or when Discord says the session can't be resumed. */
/* When ShellUI's native client asks for the token first, it is already allowed
 * to identify. Wait (in this background gateway thread, never on ShellUI's UI
 * thread) for it to become READY before the payload sends its own IDENTIFY. */
static void gw_wait_native_ready(int timeout_ms) {
    uint64_t t0 = now_ms();
    int last = -2;
    while (!g_quit.load()) {
        int st = shellui_native_gateway_status();
        if (st != last) {
            last = st;
            slog("[gw] native Discord gateway status=%d while waiting for its READY\n", st);
        }
        if (st == 9) return; /* ShellUI client is ready */
        if (now_ms() - t0 >= (uint64_t)timeout_ms) {
            slog("[gw] native Discord client did not reach READY within %d ms; leaving payload IDENTIFY unblocked\n",
                 timeout_ms);
            return;
        }
        gw_sleep(100);
    }
}

/* Coordinate the single-token IDENTIFY race without stalling ShellUI:
 *  - phase 1: payload is connecting; a native token request returns immediately
 *    and sets native_priority, then the payload waits for native READY;
 *  - phase 2: payload has sent IDENTIFY; the cave waits briefly for payload READY;
 *  - phase 3: payload is READY, so native may identify.
 * The short loop below checks native_priority again after entering phase 2,
 * which closes the race between reading the flag and sending IDENTIFY. */
static void gw_coordinate_identify(void) {
    int logged = 0;
    int claim_errors = 0;
    for (;;) {
        if (g_quit.load()) return;
        if (gw_shell_set_state(0, 1) != 0 && !logged) {
            slog("[gw] token-gate state write failed; continuing with best effort\n");
            logged = 1;
        }
        int claimed = gw_shell_claim_payload();
        if (claimed == 1) return;
        if (claimed == 0) {
            if (!logged) {
                slog("[gw] native client requested the token first; waiting for its READY\n");
                logged = 1;
            }
            gw_wait_native_ready(6000);
            if (gw_shell_clear_priority() != 0) {
                slog("[gw] could not clear native_priority; proceeding without a clean gate\n");
                gw_shell_set_state(0, 2);
                return;
            }
            continue;
        }
        if (++claim_errors >= 5) {
            slog("[gw] could not freeze ShellUI for the token claim after %d tries; proceeding\n",
                 claim_errors);
            gw_shell_set_state(0, 2);
            return;
        }
        gw_sleep(100);
    }
}

static void *main_gw_thread(void *arg) {
    (void)arg;
    srandom((unsigned)now_ms());

    std::string resume_host;      /* from READY.resume_gateway_url */
    int64_t resume_seq = -1;
    bool can_resume = false;
    uint64_t backoff_ms = 1000;
    uint64_t auth_conflict_ms = 4000;

    while (!g_quit.load()) {
        bool resuming = can_resume && !g_session_id.empty();
        const char *host = resuming && !resume_host.empty() ? resume_host.c_str() : "gateway.discord.gg";
        slog("[gw] %s wss://%s/?encoding=json&v=9\n", resuming ? "resuming via" : "connecting to", host);
        /* Tell ShellUI the payload is still connecting. A native token request
         * now returns immediately and sets native_priority; the payload will
         * wait for native READY before its own IDENTIFY. */
        gw_shell_set_state(0, 1);
        stream_ws_t *ws = stream_ws_connect(host, 443, "/?encoding=json&v=9");
        if (!ws) {
            gw_shell_set_state(0, 0);
            if (resuming) resume_host.clear(); /* fall back to the main gateway host */
            gw_sleep(backoff_ms + rand_ms(0, 1000));
            backoff_ms = backoff_ms * 2 > 60000 ? 60000 : backoff_ms * 2;
            continue;
        }

        pthread_mutex_lock(&g_mtx);
        g_main_ws = ws;
        g_st.gw_connected = 1;
        pthread_mutex_unlock(&g_mtx);

        uint64_t hb_interval = 41250;
        uint64_t last_hb = now_ms();
        uint64_t last_ping = now_ms();
        uint64_t last_pres = 0;
        uint64_t last_focus = 0;
        int64_t last_seq = resuming ? resume_seq : -1;
        int sent_identify = 0;
        int got_ready = 0;
        bool hb_acked = true;
        std::string cur_game_tid = "\x01";
        int64_t game_start_ms = 0;
        uint16_t gw_close = 0;
        uint64_t retry_ms = 0;        /* set by INVALID_SESSION: wait before reconnecting */
        uint64_t last_sysui = 0;
        int sysui_logged = -2;

        while (!g_quit.load()) {
            uint64_t t = now_ms();
            if (sent_identify && t - last_hb >= hb_interval) {
                if (!hb_acked) {
                    /* No HEARTBEAT_ACK since the last beat: the connection is dead. */
                    slog("[gw] heartbeat not acknowledged, reconnecting\n");
                    break;
                }
                json hb = {{"op", 1}, {"d", last_seq >= 0 ? json(last_seq) : json(nullptr)}};
                ws_send_json(ws, hb);
                last_hb = t;
                hb_acked = false;
            }
            if (t - last_focus >= 1000) {
                last_focus = t;
                g_focused_app.store(presence_focused_app_id());
            }
            /* The native Full Screen PiP is a ShellUI overlay and can sit above
             * the Control Center. Poll the system service that tells an
             * application when the system UI is on top, so the PiP can get out
             * of the way and Game Base remains usable. */
            if (t - last_sysui >= 100) {
                last_sysui = t;
                int ui = presence_system_ui_overlaid();
                g_system_ui.store(ui);
                g_system_ui_ms.store(t);
                if (ui == 1) g_system_ui_seen.store(1);
                if (ui != sysui_logged) {
                    sysui_logged = ui;
                    if (ui < 0) slog("[ui] system UI status unavailable\n");
                    else slog("[ui] system UI overlaid=%d\n", ui);
                }
            }
            if (got_ready && (last_pres == 0 || t - last_pres >= 5000)) {
                last_pres = t;
                char gtid[16] = {0}, gname[128] = {0};
                uint32_t gapp = 0;
                presence_detect_game(gtid, sizeof(gtid), gname, sizeof(gname), &gapp);
                if (g_user_away.load()) {
                    /* Rest mode keeps the game suspended, but nobody is playing it. */
                    gtid[0] = '\0';
                    gname[0] = '\0';
                    gapp = 0;
                }
                g_game_app.store(gapp);
                int icon_ready = g_pres_dirty.exchange(0);
                if (cur_game_tid != gtid || icon_ready) {
                    if (cur_game_tid != gtid) game_start_ms = stream_ws_utc_now_ms();
                    cur_game_tid = gtid;
                    g_no_game.store(gtid[0] == 0);
                    pthread_mutex_lock(&g_mtx);
                    snprintf(g_st.game_title_id, sizeof(g_st.game_title_id), "%s", gtid);
                    snprintf(g_st.game_title, sizeof(g_st.game_title), "%s", gname);
                    pthread_mutex_unlock(&g_mtx);

                    json acts = json::array();
                    if (gname[0]) {
                        json act = {
                            {"name", std::string(gname)},
                            {"type", 0},
                            {"platform", "ps5"},
                            {"timestamps", {{"start", game_start_ms}}}
                        };
                        std::string icon = presence_icon(gtid);
                        if (!icon.empty()) {
                            act["application_id"] = DNG_PRESENCE_APP_ID;
                            act["assets"] = {{"large_image", icon}, {"large_text", std::string(gname)}};
                        }
                        acts.push_back(act);
                    }
                    json pres = {
                        {"op", 3},
                        {"d", {
                            {"since", 0},
                            {"activities", acts},
                            {"status", "online"},
                            {"afk", false}
                        }}
                    };
                    ws_send_json(ws, pres);
                    slog("[presence] active game: %s '%s' -> OP 3 PRESENCE_UPDATE\n",
                         gtid[0] ? gtid : "(none)", gname[0] ? gname : "Home");
                }
            }

            /* Check pending UI actions */
            int do_claim_voice = 0, do_create = 0, do_delete = 0, do_launch = 0;
            int use_bridge_now = 0;
            int do_watch = 0, do_unwatch = 0, watch_bridge = 0;
            std::string gid, cid, skey;
            std::string watch_key;
            pthread_mutex_lock(&g_mtx);
            if (g_want_stop) {
                bool was_active = g_st.state == STREAM_STATE_LIVE ||
                                  g_st.state == STREAM_STATE_CONNECTING ||
                                  g_st.state == STREAM_STATE_STOPPING;
                g_want_stop = 0;
                g_want_stream = 0;
                g_waiting_voice_claim = 0;
                g_stream_stop.store(1);
                use_bridge_now = g_use_bridge;
                if (!g_stream_key.empty()) {
                    skey = g_stream_key;
                    g_stream_key.clear();
                    do_delete = 1;
                }
                g_have_stream_create = 0;
                g_have_stream_server = 0;
                if (!g_stream_thr_running && g_st.state != STREAM_STATE_ERROR)
                    g_st.state = STREAM_STATE_IDLE;
                if (was_active) stream_sfx_play(STREAM_SFX_STREAM_END);
            } else if (g_want_stream && g_st.in_voice && !g_stream_thr_running &&
                       !g_stream_key.empty()) {
                /* Discord still holds our previous stream (the stream connection
                 * dropped, or a start timed out after STREAM_CREATE). It doesn't
                 * answer a new STREAM_CREATE until that one is deleted. */
                skey = g_stream_key;
                g_stream_key.clear();
                if (g_voice_session_id != g_session_id && bridge_is_ready())
                    g_use_bridge = 1;
                use_bridge_now = g_use_bridge;
                do_delete = 1;
                g_st.state = STREAM_STATE_CONNECTING;
                g_stream_not_before_ms = t + 1500;
            } else if (g_want_stream && g_st.in_voice && !g_stream_thr_running &&
                       t >= g_stream_not_before_ms) {
                g_want_stream = 0;
                gid = g_st.guild_id;
                cid = g_st.channel_id;
                g_have_stream_create = 0;
                g_have_stream_server = 0;
                g_st.state = STREAM_STATE_CONNECTING;
                g_connect_start_ms = t;
                g_st.last_error[0] = '\0';
                g_st.video_frames = 0;
                g_st.video_keyframes = 0;
                g_st.video_bytes = 0;
                g_st.audio_packets = 0;
                g_st.audio_bytes = 0;
                if (g_voice_session_id != g_session_id && bridge_is_ready()) {
                    /* Simultaneous Game Base voice + Go Live via SceDiscordDaemon bridge! */
                    dd_bridge_ctx bctx;
                    if (bridge_read(&bctx) == 0) {
                        g_dd_last_sc_seq = bctx.sc_seq;
                        g_dd_last_ssu_seq = bctx.ssu_seq;
                    }
                    g_use_bridge = 1;
                    use_bridge_now = 1;
                    g_waiting_voice_claim = 0;
                    do_create = 1;
                } else if (g_voice_session_id != g_session_id && g_dd_pid > 0) {
                    /* SceDiscordDaemon is active — never send OP 4 voice-claim (which would kick PS5 out of voice!) */
                    slog("[gw] daemon bridge armed (pid=%d) but gw_ws not captured yet — aborting start to keep voice alive\n", (int)g_dd_pid);
                    g_use_bridge = 0;
                    g_st.state = STREAM_STATE_IDLE;
                    snprintf(g_st.last_error, sizeof(g_st.last_error), "voice bridge warming up, retry");
                } else if (g_voice_session_id != g_session_id) {
                    g_use_bridge = 0;
                    use_bridge_now = 0;
                    g_waiting_voice_claim = 1;
                    do_claim_voice = 1;
                } else {
                    g_use_bridge = 0;
                    use_bridge_now = 0;
                    g_waiting_voice_claim = 0;
                    do_create = 1;
                }
            }
            if (g_st.state == STREAM_STATE_CONNECTING && !g_stream_thr_running &&
                g_connect_start_ms > 0 && t - g_connect_start_ms >= 15000) {
                g_connect_start_ms = 0;
                g_waiting_voice_claim = 0;
                g_have_stream_create = 0;
                g_have_stream_server = 0;
                if (g_stream_retry_cnt > 0 && g_stream_retry_cnt < 5 && g_st.in_voice) {
                    /* An auto-reconnect attempt got no answer: try the next one. */
                    g_stream_retry_cnt++;
                    g_want_stream = 1;
                    g_stream_not_before_ms = t + 2000ULL * (uint64_t)g_stream_retry_cnt;
                    slog("[gw] connect timed out after 15s -> auto-reconnect attempt %d/5\n",
                         g_stream_retry_cnt);
                } else {
                    slog("[gw] connect timed out after 15s -> resetting to idle\n");
                    g_st.state = STREAM_STATE_IDLE;
                    g_stream_retry_cnt = 0;
                    snprintf(g_st.last_error, sizeof(g_st.last_error), "connect timeout");
                }
            }
            if (!do_delete && !g_want_stream && !g_stream_thr_running && !g_stream_key.empty() &&
                (g_st.state == STREAM_STATE_IDLE || g_st.state == STREAM_STATE_ERROR)) {
                /* We gave up (or the session ended on an error), but Discord still
                 * holds our stream: without a delete it stays "Live" in voice and
                 * Stop does nothing because we're already idle. */
                skey = g_stream_key;
                g_stream_key.clear();
                use_bridge_now = g_use_bridge;
                do_delete = 1;
            }
            if (g_watch.send_pending && !g_watch.sent && !g_watch.stop_pending) {
                if (!g_st.gw_connected || !g_st.in_voice) {
                    g_watch.error = 1;
                    g_watch.error_msg = "Join a Discord voice channel first";
                    g_watch.send_pending = 0;
                } else if (g_voice_session_id != g_session_id) {
                    if (bridge_is_ready()) {
                        g_watch.use_bridge = 1;
                        g_watch.session_id = g_voice_session_id;
                        bridge_set_watch_key_locked(g_watch.key);
                        do_watch = 1;
                        watch_bridge = 1;
                        watch_key = g_watch.key;
                        g_watch.send_pending = 0;
                        g_watch.sent = 1;
                    } else if (t >= g_watch.send_deadline_ms) {
                        g_watch.error = 1;
                        g_watch.error_msg = "Voice bridge warming up";
                        g_watch.send_pending = 0;
                    }
                } else {
                    g_watch.use_bridge = 0;
                    g_watch.session_id = g_session_id;
                    do_watch = 1;
                    watch_bridge = 0;
                    watch_key = g_watch.key;
                    g_watch.send_pending = 0;
                    g_watch.sent = 1;
                }
            }
            if (g_watch.stop_pending) {
                g_watch.stop_pending = 0;
                if (g_watch.sent && !g_watch.ended) {
                    do_unwatch = 1;
                    watch_bridge = g_watch.use_bridge;
                    watch_key = g_watch.key;
                }
                if (g_dd_pid > 0 && g_dd_cave) bridge_set_watch_key_locked(std::string());
                g_watch.active = 0;
                g_watch.ready = 0;
                g_watch.have_create = 0;
                g_watch.have_server = 0;
                g_watch.sent = 0;
                g_watch.send_pending = 0;
                g_watch.ended = 0;
                g_watch.error = 0;
                g_watch.error_msg.clear();
            }
            if ((g_use_bridge || g_watch.active) && bridge_is_ready()) {
                dd_bridge_ctx bctx;
                if (bridge_read(&bctx) == 0) {
                    bctx.sc_stream_key[sizeof(bctx.sc_stream_key) - 1] = '\0';
                    bctx.sc_rtc_server_id[sizeof(bctx.sc_rtc_server_id) - 1] = '\0';
                    bctx.sc_rtc_channel_id[sizeof(bctx.sc_rtc_channel_id) - 1] = '\0';
                    bctx.ssu_stream_key[sizeof(bctx.ssu_stream_key) - 1] = '\0';
                    bctx.ssu_endpoint[sizeof(bctx.ssu_endpoint) - 1] = '\0';
                    bctx.ssu_token[sizeof(bctx.ssu_token) - 1] = '\0';
                    bctx.watch_key[sizeof(bctx.watch_key) - 1] = '\0';
                    bctx.watch_rtc_server_id[sizeof(bctx.watch_rtc_server_id) - 1] = '\0';
                    bctx.watch_rtc_channel_id[sizeof(bctx.watch_rtc_channel_id) - 1] = '\0';
                    bctx.watch_endpoint[sizeof(bctx.watch_endpoint) - 1] = '\0';
                    bctx.watch_token[sizeof(bctx.watch_token) - 1] = '\0';

                    if (g_use_bridge && !g_stream_thr_running) {
                    if (bctx.sc_seq != g_dd_last_sc_seq) {
                        g_dd_last_sc_seq = bctx.sc_seq;
                        if (!bctx.sc_rtc_server_id[0] || !bctx.sc_rtc_channel_id[0]) {
                            /* Seen right after STREAM_DELETE: no RTC server yet. Accepting it
                             * would mark a stream as created with nothing to connect to. */
                            /* The key ends in the streamer's user id; the logger masks
                             * ids, so say whether it's ours. */
                            const char *k = bctx.sc_stream_key;
                            size_t kl = strlen(k), ul = strlen(g_st.user_id);
                            int self = (ul > 0 && kl > ul && k[kl - ul - 1] == ':' &&
                                        strcmp(k + kl - ul, g_st.user_id) == 0);
                            slog("[bridge] ignored STREAM_CREATE without rtc server (key=%s, %s)\n",
                                 k, self ? "ours" : "another user's");
                            if (self && !g_stream_thr_running &&
                                !(g_last_deleted_key == k && t - g_last_deleted_ms < 10000)) {
                                /* Discord still holds a stream of ours with no server, e.g.
                                 * left by an earlier run of the payload. It won't answer a
                                 * new STREAM_CREATE until that one is deleted. */
                                slog("[bridge] stale stream of ours -> deleting it\n");
                                if (g_stream_key.empty()) g_stream_key = k;
                                if (g_st.state == STREAM_STATE_CONNECTING && !g_want_stream) {
                                    g_want_stream = 1; /* re-send STREAM_CREATE after the delete */
                                }
                            }
                        } else {
                            g_stream_key     = bctx.sc_stream_key;
                            persist_self_stream_key(g_stream_key);
                            g_rtc_server_id  = bctx.sc_rtc_server_id;
                            g_rtc_channel_id = bctx.sc_rtc_channel_id;
                            g_have_stream_create = 1;
                            slog("[bridge] STREAM_CREATE key=%s rtc_srv=%s rtc_ch=%s\n",
                                 g_stream_key.c_str(), g_rtc_server_id.c_str(), g_rtc_channel_id.c_str());
                        }
                    }
                    if (bctx.ssu_seq != g_dd_last_ssu_seq) {
                        g_dd_last_ssu_seq = bctx.ssu_seq;
                        g_stream_endpoint = bctx.ssu_endpoint;
                        g_stream_token    = bctx.ssu_token;
                        if (!g_stream_endpoint.empty() && !g_stream_token.empty()) {
                            g_have_stream_server = 1;
                        }
                        slog("[bridge] STREAM_SERVER_UPDATE endpoint=%s\n", g_stream_endpoint.c_str());
                    }
                    }

                    if (g_watch.active) {
                        if (bctx.watch_sc_seq != g_dd_last_watch_sc_seq) {
                            g_dd_last_watch_sc_seq = bctx.watch_sc_seq;
                            if (g_watch.key == bctx.watch_key) {
                                g_watch.rtc_server_id = bctx.watch_rtc_server_id;
                                g_watch.rtc_channel_id = bctx.watch_rtc_channel_id;
                                g_watch.have_create = 1;
                                if (g_watch.have_server && !g_watch.endpoint.empty() &&
                                    !g_watch.token.empty())
                                    g_watch.ready = 1;
                                slog("[bridge] watch STREAM_CREATE key=%s rtc_srv=%s rtc_ch=%s\n",
                                     bctx.watch_key, bctx.watch_rtc_server_id,
                                     bctx.watch_rtc_channel_id);
                            }
                        }
                        if (bctx.watch_ssu_seq != g_dd_last_watch_ssu_seq) {
                            g_dd_last_watch_ssu_seq = bctx.watch_ssu_seq;
                            if (g_watch.key == bctx.watch_key) {
                                g_watch.endpoint = bctx.watch_endpoint;
                                g_watch.token = bctx.watch_token;
                                g_watch.have_server = !g_watch.endpoint.empty() && !g_watch.token.empty();
                                if (g_watch.have_create && g_watch.have_server) g_watch.ready = 1;
                                slog("[bridge] watch STREAM_SERVER_UPDATE endpoint=%s\n",
                                     g_watch.endpoint.c_str());
                            }
                        }
                        if (bctx.watch_delete_seq != g_dd_last_watch_delete_seq) {
                            g_dd_last_watch_delete_seq = bctx.watch_delete_seq;
                            if (g_watch.key == bctx.watch_key) {
                                std::string reason = bctx.watch_delete_reason;
                                slog("[bridge] watch STREAM_DELETE reason=%s\n",
                                     reason.empty() ? "unknown" : reason.c_str());
                                watch_mark_deleted_locked(reason);
                            }
                        }
                        if (bctx.watch_update_seq != g_dd_last_watch_update_seq) {
                            g_dd_last_watch_update_seq = bctx.watch_update_seq;
                            if (g_watch.key == bctx.watch_key)
                                slog("[bridge] watch STREAM_UPDATE paused=%u\n",
                                     (unsigned)bctx.watch_paused);
                        }
                        if (bctx.self_viewer_count != g_dd_last_self_viewers) {
                            g_dd_last_self_viewers = bctx.self_viewer_count;
                            g_st.viewer_count = bctx.self_viewer_count;
                            slog("[bridge] self STREAM_UPDATE viewers=%u\n",
                                 (unsigned)bctx.self_viewer_count);
                        }
                        if (bctx.self_update_seq != g_dd_last_self_update_seq) {
                            g_dd_last_self_update_seq = bctx.self_update_seq;
                            slog("[bridge] self STREAM_UPDATE seen seq=%u viewers=%u viewer_ids=%u\n",
                                 (unsigned)bctx.self_update_seq,
                                 (unsigned)bctx.self_viewer_count,
                                 (unsigned)bctx.self_viewer_ids_seq);
                        }
                        if (bctx.self_viewer_ids_seq != g_dd_last_self_viewer_ids_seq) {
                            g_dd_last_self_viewer_ids_seq = bctx.self_viewer_ids_seq;
                            slog("[bridge] self viewer_ids seq=%u count=%u\n",
                                 (unsigned)bctx.self_viewer_ids_seq,
                                 (unsigned)bctx.self_viewer_count);
                        }
                    }
                }
            }
            if (g_have_stream_create && g_have_stream_server && !g_stream_thr_running) {
                g_have_stream_create = 0;
                g_have_stream_server = 0;
                g_stream_stop.store(0);
                g_stream_thr_running = 1;
                do_launch = 1;
            }
            if (g_stream_thr_running && !g_stream_key.empty() && t - last_ping >= 20000) {
                skey = g_stream_key;
                use_bridge_now = g_use_bridge;
                last_ping = t;
            }
            pthread_mutex_unlock(&g_mtx);

            if (sent_identify && got_ready) {
                std::string call_sync;
                pthread_mutex_lock(&g_mtx);
                if (g_call_sync_pending) {
                    g_call_sync_pending = 0;
                    std::string candidate = g_call_sync_channel;
                    bool private_channel = false;
                    for (const auto &dm : g_dms) {
                        if (dm.id == candidate) { private_channel = true; break; }
                    }
                    if (private_channel) call_sync = candidate;
                    else slog("[gw] CALL_CONNECT ignored non-private channel=%s\n",
                              candidate.c_str());
                }
                pthread_mutex_unlock(&g_mtx);
                if (!call_sync.empty()) {
                    ws_send_json(ws, {{"op", 13}, {"d", {{"channel_id", call_sync}}}});
                    slog("[gw] sending OP 13 CALL_CONNECT channel=%s\n",
                         call_sync.c_str());
                }
            }

            if (do_delete) {
                slog("[gw] sending OP 19 STREAM_DELETE (%s, bridge=%d)\n", skey.c_str(), use_bridge_now);
                pthread_mutex_lock(&g_mtx);
                g_last_deleted_key = skey;
                g_last_deleted_ms = t;
                pthread_mutex_unlock(&g_mtx);
                json j = {{"op", 19}, {"d", {{"stream_key", skey}}}};
                if (use_bridge_now) bridge_send_json(j); else ws_send_json(ws, j);
            } else if (!skey.empty() && !do_create && !do_claim_voice) {
                json j = {{"op", 21}, {"d", {{"stream_key", skey}}}};
                if (use_bridge_now) bridge_send_json(j); else ws_send_json(ws, j);
            }
            if (do_claim_voice) {
                slog("[gw] claiming voice session via OP 4 (guild=%s chan=%s)\n", gid.c_str(), cid.c_str());
                json vsu = {
                    {"op", 4},
                    {"d", {
                        {"guild_id", gid.empty() ? json(nullptr) : json(gid)},
                        {"channel_id", cid},
                        {"self_mute", false},
                        {"self_deaf", false},
                        {"self_video", false}
                    }}
                };
                ws_send_json(ws, vsu);
            }
            if (do_create) {
                slog("[gw] sending OP 18 STREAM_CREATE (guild=%s chan=%s bridge=%d)\n",
                     gid.c_str(), cid.c_str(), use_bridge_now);
                json sc = {
                    {"op", 18},
                    {"d", {
                        {"type", gid.empty() ? "call" : "guild"},
                        {"guild_id", gid.empty() ? json(nullptr) : json(gid)},
                        {"channel_id", cid},
                        {"preferred_region", nullptr}
                    }}
                };
                if (use_bridge_now) {
                    int brc = bridge_send_json(sc);
                    usleep(100000); /* wait 100ms for ws_poll tick */
                    dd_bridge_ctx bctx;
                    if (bridge_read(&bctx) == 0) {
                        slog("[bridge] +100ms(rc=%d): gw_ws=%#lx poll_ws=%#lx poll_st=%llu gw_send=%llu ws_poll=%llu cmd_sent=%llu ready=%u sc=%u ssu=%u\n",
                             brc, (unsigned long)bctx.gw_ws, (unsigned long)bctx.last_poll_ws,
                             (unsigned long long)bctx.last_poll_state,
                             (unsigned long long)bctx.cnt_gw_send,
                             (unsigned long long)bctx.cnt_ws_poll,
                             (unsigned long long)bctx.cnt_cmd_sent,
                             bctx.cmd_ready, bctx.sc_seq, bctx.ssu_seq);
                    }
                    if (brc != 0) {
                        pthread_mutex_lock(&g_mtx);
                        if (g_st.state == STREAM_STATE_CONNECTING && !g_stream_thr_running) {
                            g_st.state = STREAM_STATE_IDLE;
                            g_connect_start_ms = 0;
                            snprintf(g_st.last_error, sizeof(g_st.last_error), "bridge write failed, retry");
                        }
                        pthread_mutex_unlock(&g_mtx);
                    }
                } else {
                    ws_send_json(ws, sc);
                }
            }
            if (do_watch) {
                slog("[gw] sending OP 20 STREAM_WATCH key=%s (bridge=%d)\n",
                     watch_key.c_str(), watch_bridge);
                json wj = {{"op", 20}, {"d", {{"stream_key", watch_key}}}};
                if (watch_bridge) {
                    if (bridge_send_json(wj) != 0) {
                        pthread_mutex_lock(&g_mtx);
                        g_watch.error = 1;
                        g_watch.error_msg = "Could not send watch request through the voice bridge";
                        pthread_mutex_unlock(&g_mtx);
                    }
                } else {
                    ws_send_json(ws, wj);
                }
            }
            if (do_unwatch) {
                slog("[gw] sending OP 19 STREAM_DELETE (watch key=%s, bridge=%d)\n",
                     watch_key.c_str(), watch_bridge);
                json dj = {{"op", 19}, {"d", {{"stream_key", watch_key}}}};
                if (watch_bridge) bridge_send_json(dj); else ws_send_json(ws, dj);
            }
            int want_pause = g_want_paused.exchange(-1);
            std::string pause_key;
            int pause_bridge = 0;
            pthread_mutex_lock(&g_mtx);
            if (want_pause >= 0 && !g_stream_key.empty()) {
                pause_key = g_stream_key;
                pause_bridge = g_use_bridge;
            }
            pthread_mutex_unlock(&g_mtx);
            if (want_pause >= 0 && !pause_key.empty()) {
                json pj = {
                    {"op", 22},
                    {"d", {{"stream_key", pause_key}, {"paused", want_pause != 0}}}
                };
                if (pause_bridge) bridge_send_json(pj); else ws_send_json(ws, pj);
            }

            if (do_launch) {
                pthread_create(&g_stream_thr, NULL, stream_session_thread, NULL);
                pthread_detach(g_stream_thr);
            }

            uint8_t op_ws = 0;
            uint8_t *buf = NULL;
            size_t len = 0;
            uint16_t close_code = 0;
            int rr = stream_ws_recv(ws, 100, &op_ws, &buf, &len, &close_code);
            if (rr < 0) {
                slog("[gw] Main WS closed (code=%u)\n", (unsigned)close_code);
                gw_close = close_code;
                break;
            }
            if (rr == 0) continue;

            if (op_ws == WS_OP_TEXT) {
                json msg;
                try {
                    msg = json::parse((const char *)buf, (const char *)buf + len, nullptr, false);
                } catch (const std::bad_alloc &) {
                    slog("[gw] out of memory parsing a %zu byte message, reconnecting\n", len);
                    free(buf);
                    break;
                }
                if (msg.is_discarded())
                    slog("[gw] ignored a %zu byte message that isn't valid JSON\n", len);
                if (!msg.is_discarded() && msg.contains("op")) {
                    int op = msg["op"].get<int>();
                    if (msg.contains("s") && msg["s"].is_number_integer()) {
                        last_seq = msg["s"].get<int64_t>();
                    }
                    if (op == 10) { /* HELLO */
                        if (msg.contains("d") && msg["d"].contains("heartbeat_interval"))
                            hb_interval = (uint64_t)msg["d"]["heartbeat_interval"].get<double>();
                        gw_coordinate_identify();
                        if (g_quit.load()) break;
                        if (resuming) {
                            json res = {
                                {"op", 6},
                                {"d", {{"token", g_token}, {"session_id", g_session_id}, {"seq", last_seq}}}
                            };
                            ws_send_json(ws, res);
                        } else {
                            /* Web-consistent IDENTIFY matching the QR remote-auth session:
                             * same Chrome/Windows super properties, no bot/OAuth2 "intents". */
                            json ident = {
                                {"op", 2},
                                {"d", {
                                    {"token", g_token},
                                    {"capabilities", 30717},
                                    {"properties", json::parse(dng_ident_web_properties())},
                                    {"presence", {
                                        {"status", "online"},
                                        {"since", 0},
                                        {"activities", json::array()},
                                        {"afk", false}
                                    }},
                                    {"compress", false},
                                    {"client_state", {
                                        {"guild_versions", json::object()}
                                    }}
                                }}
                            };
                            ws_send_json(ws, ident);
                            slog("[gw] HELLO received, sent IDENTIFY\n");
                        }
                        sent_identify = 1;
                        /* First heartbeat after interval * jitter, as the spec asks. */
                        last_hb = now_ms() - rand_ms(0, hb_interval);
                        hb_acked = true;
                    } else if (op == 11) { /* HEARTBEAT_ACK */
                        hb_acked = true;
                    } else if (op == 1) { /* server asks for a heartbeat now */
                        json hb = {{"op", 1}, {"d", last_seq >= 0 ? json(last_seq) : json(nullptr)}};
                        ws_send_json(ws, hb);
                    } else if (op == 7) { /* RECONNECT: resume on a new connection */
                        slog("[gw] server requested reconnect\n");
                        free(buf);
                        break;
                    } else if (op == 9) { /* INVALID_SESSION */
                        bool resumable = msg.contains("d") && msg["d"].is_boolean() && msg["d"].get<bool>();
                        slog("[gw] session invalidated (resumable=%d)\n", (int)resumable);
                        if (!resumable) can_resume = false;
                        retry_ms = rand_ms(1000, 5000);
                        free(buf);
                        break;
                    } else if (op == 0 && msg.contains("t") && msg["t"].is_string()) {
                        std::string evt = msg["t"].get<std::string>();
                        const json &d = msg["d"];

                        if (evt == "READY") {
                            std::string uid = d.contains("user") ? d["user"].value("id", "") : "";
                            std::string uname = d.contains("user") ? d["user"].value("username", "") : "";
                            std::string sid = d.value("session_id", "");

                            std::string found_gid, found_cid, found_vsid;
                            find_self_voice(d, uid, found_gid, found_cid, found_vsid);
                            cache_guilds_from_ready(d);
                            cache_private_channels_from_ready(d, uid);
                            std::map<std::string, user_info> found_users;
                            collect_ready_users(d, found_users);

                            pthread_mutex_lock(&g_mtx);
                            g_session_id = sid;
                            snprintf(g_st.user_id, sizeof(g_st.user_id), "%s", uid.c_str());
                            snprintf(g_st.username, sizeof(g_st.username), "%s", uname.c_str());
                            bridge_write_self_user_locked(g_st.user_id);
                            g_user_names.clear();
                            merge_users_locked(found_users);
                            reset_streams_from_ready_locked(d);
                            g_st.in_voice = 0;
                            g_st.guild_id[0] = '\0';
                            g_st.channel_id[0] = '\0';
                            g_voice_session_id.clear();
                            if (!found_cid.empty()) {
                                snprintf(g_st.guild_id, sizeof(g_st.guild_id), "%s", found_gid.c_str());
                                snprintf(g_st.channel_id, sizeof(g_st.channel_id), "%s", found_cid.c_str());
                                g_voice_session_id = found_vsid;
                                g_st.in_voice = 1;
                            }
                            pthread_mutex_unlock(&g_mtx);
                            got_ready = 1;
                            last_pres = 0;
                            std::string rurl = d.value("resume_gateway_url", "");
                            if (rurl.rfind("wss://", 0) == 0) rurl.erase(0, 6);
                            while (!rurl.empty() && rurl.back() == '/') rurl.pop_back();
                            resume_host = rurl;
                            can_resume = true;
                            backoff_ms = 1000;
                            log_redact_secret(uname.c_str());
                            log_redact_secret(uid.c_str());
                            log_redact_secret(sid.c_str());
                            slog("[gw] READY in_voice=%d (%zu bytes)\n", !found_cid.empty(), len);
                            auth_conflict_ms = 4000;
                            gw_shell_set_state(1, 3);
                        } else if (evt == "READY_SUPPLEMENTAL") {
                            /* With PRIORITIZED_READY_PAYLOAD (capability 32), guild voice
                             * states can arrive here instead of in READY. */
                            std::string gid, cid, vsid;
                            std::map<std::string, user_info> found_users;
                            collect_ready_users(d, found_users);
                            if (d.contains("private_channels")) {
                                std::string self_id;
                                pthread_mutex_lock(&g_mtx);
                                self_id = g_st.user_id;
                                pthread_mutex_unlock(&g_mtx);
                                cache_private_channels_from_ready(d, self_id);
                            }
                            pthread_mutex_lock(&g_mtx);
                            std::string uid = g_st.user_id;
                            merge_users_locked(found_users);
                            if (d.contains("guilds") && d["guilds"].is_array()) {
                                for (const auto &g : d["guilds"]) update_streams_from_guild_locked(g);
                            }
                            pthread_mutex_unlock(&g_mtx);
                            if (find_self_voice(d, uid, gid, cid, vsid)) {
                                pthread_mutex_lock(&g_mtx);
                                snprintf(g_st.guild_id, sizeof(g_st.guild_id), "%s", gid.c_str());
                                snprintf(g_st.channel_id, sizeof(g_st.channel_id), "%s", cid.c_str());
                                g_voice_session_id = vsid;
                                g_st.in_voice = 1;
                                pthread_mutex_unlock(&g_mtx);
                                slog("[gw] READY_SUPPLEMENTAL in_voice=1\n");
                            }
                        } else if (evt == "RESUMED") {
                            got_ready = 1;
                            last_pres = 0;
                            backoff_ms = 1000;
                            gw_shell_set_state(1, 3);
                            slog("[gw] RESUMED\n");
                        } else if (evt == "GUILD_CREATE") {
                            cache_single_guild(d);
                            {
                                std::map<std::string, user_info> found_users;
                                collect_guild_users(d, found_users);
                                pthread_mutex_lock(&g_mtx);
                                merge_users_locked(found_users);
                                update_streams_from_guild_locked(d);
                                pthread_mutex_unlock(&g_mtx);
                            }
                        } else if (evt == "CHANNEL_CREATE" || evt == "CHANNEL_UPDATE") {
                            if (jstr(d, "guild_id").empty()) {
                                std::string self_id;
                                pthread_mutex_lock(&g_mtx);
                                self_id = g_st.user_id;
                                pthread_mutex_unlock(&g_mtx);
                                cached_dm dm;
                                if (parse_private_channel(d, self_id, dm)) {
                                    pthread_mutex_lock(&g_mtx);
                                    bool found = false;
                                    for (auto &ex : g_dms) {
                                        if (ex.id == dm.id) { ex = dm; found = true; break; }
                                    }
                                    if (!found) g_dms.push_back(std::move(dm));
                                    pthread_mutex_unlock(&g_mtx);
                                }
                            }
                        } else if (evt == "CHANNEL_DELETE") {
                            if (jstr(d, "guild_id").empty()) {
                                std::string id = jstr(d, "id");
                                pthread_mutex_lock(&g_mtx);
                                g_dms.erase(std::remove_if(g_dms.begin(), g_dms.end(),
                                    [&](const cached_dm &x) { return x.id == id; }),
                                    g_dms.end());
                                pthread_mutex_unlock(&g_mtx);
                            }
                        } else if (evt == "MESSAGE_CREATE") {
                            push_chat_toast(d);
                        } else if (evt == "CALL_CREATE" || evt == "CALL_UPDATE") {
                            std::string cid_call = jstr(d, "channel_id");
                            if (!cid_call.empty() && d.contains("voice_states") &&
                                d["voice_states"].is_array()) {
                                int nvs = 0, self_seen = 0, self_joined_call = 0;
                                int was_in_call = 0;
                                std::vector<std::string> present_peers;
                                std::string self_vsid;
                                pthread_mutex_lock(&g_mtx);
                                was_in_call = g_st.in_voice && g_st.guild_id[0] == '\0' &&
                                              std::string(g_st.channel_id) == cid_call;
                                /* CALL_CREATE/UPDATE carries the whole current
                                 * call roster; rebuild this call's stream list. */
                                for (auto it = g_streams.begin(); it != g_streams.end();) {
                                    if (it->second.guild_id.empty() &&
                                        it->second.channel_id == cid_call)
                                        it = g_streams.erase(it);
                                    else
                                        ++it;
                                }
                                for (const auto &vs : d["voice_states"]) {
                                    if (!vs.is_object()) continue;
                                    std::string uid = jstr(vs, "user_id");
                                    if (uid == std::string(g_st.user_id)) {
                                        self_seen = 1;
                                        self_vsid = jstr(vs, "session_id");
                                    } else if (!uid.empty()) {
                                        present_peers.push_back(uid);
                                    }
                                    apply_voice_state_locked(vs, "");
                                    nvs++;
                                }
                                if (self_seen) {
                                    if (!g_st.in_voice ||
                                        std::string(g_st.channel_id) != cid_call)
                                        self_joined_call = 1;
                                    snprintf(g_st.channel_id, sizeof(g_st.channel_id),
                                             "%s", cid_call.c_str());
                                    g_st.guild_id[0] = '\0';
                                    g_st.in_voice = 1;
                                    g_voice_session_id = self_vsid;
                                }
                                if (self_seen) {
                                    if (!was_in_call || !g_dm_peer_map_valid) {
                                        g_dm_voice_peers.clear();
                                        for (const auto &u : present_peers)
                                            g_dm_voice_peers[u] = cid_call;
                                        g_dm_peer_map_valid = true;
                                    } else {
                                        for (const auto &u : present_peers) {
                                            if (!g_dm_voice_peers.count(u))
                                                stream_sfx_play(STREAM_SFX_JOIN);
                                        }
                                        for (auto it = g_dm_voice_peers.begin();
                                             it != g_dm_voice_peers.end();) {
                                            if (std::find(present_peers.begin(), present_peers.end(),
                                                          it->first) == present_peers.end()) {
                                                stream_sfx_play(STREAM_SFX_LEAVE);
                                                it = g_dm_voice_peers.erase(it);
                                            } else {
                                                ++it;
                                            }
                                        }
                                        for (const auto &u : present_peers)
                                            g_dm_voice_peers[u] = cid_call;
                                    }
                                }
                                pthread_mutex_unlock(&g_mtx);
                                if (self_joined_call) stream_sfx_play(STREAM_SFX_JOIN);
                                slog("[gw] %s channel=%s voice_states=%d self=%d\n",
                                     evt.c_str(), cid_call.c_str(), nvs, self_seen);
                            }
                        } else if (evt == "CALL_DELETE") {
                            std::string cid_call = jstr(d, "channel_id");
                            int self_left_call = 0;
                            pthread_mutex_lock(&g_mtx);
                            for (auto it = g_streams.begin(); it != g_streams.end();) {
                                if (it->second.guild_id.empty() &&
                                    it->second.channel_id == cid_call)
                                    it = g_streams.erase(it);
                                else
                                    ++it;
                            }
                            if (g_st.channel_id[0] && cid_call == g_st.channel_id &&
                                g_st.guild_id[0] == '\0') {
                                self_left_call = 1;
                                g_dm_voice_peers.clear();
                                g_dm_peer_map_valid = false;
                                g_st.in_voice = 0;
                                g_st.channel_id[0] = '\0';
                                g_voice_session_id.clear();
                            }
                            if (g_watch.active && !cid_call.empty()) {
                                std::string prefix = "call:" + cid_call + ":";
                                if (g_watch.key.rfind(prefix, 0) == 0)
                                    watch_mark_deleted_locked("Call ended");
                            }
                            pthread_mutex_unlock(&g_mtx);
                            if (self_left_call) stream_sfx_play(STREAM_SFX_LEAVE);
                            slog("[gw] CALL_DELETE channel=%s\n", cid_call.c_str());
                        } else if (evt == "VOICE_STATE_UPDATE") {
                            std::string uid = jstr(d, "user_id");
                            std::string vsid = jstr(d, "session_id");
                            std::string gid = jstr(d, "guild_id");
                            std::string sidnown = jstr(d, "channel_id");
                            bool has_stream_field = d.contains("self_stream") && d["self_stream"].is_boolean();
                            bool now_live = has_stream_field && d["self_stream"].get<bool>();
                            std::string started_stream;
                            std::string started_key;
                            int self_joined = 0, self_left = 0;
                            std::map<std::string, user_info> found_users;
                            if (d.contains("member") && d["member"].is_object())
                                collect_member_json(d["member"], found_users);
                            else if (d.contains("user") && d["user"].is_object())
                                collect_user_json(d["user"], "", found_users);
                            pthread_mutex_lock(&g_mtx);
                            merge_users_locked(found_users);
                            if (uid == g_st.user_id) {
                                bool was_in_voice = g_st.in_voice != 0;
                                std::string old_chan = g_st.channel_id;
                                std::string old_gid = g_st.guild_id;
                                if (d.contains("channel_id") && d["channel_id"].is_string()) {
                                    std::string cid_new = d["channel_id"].get<std::string>();
                                    std::string gid_new = (d.contains("guild_id") && d["guild_id"].is_string())
                                                          ? d["guild_id"].get<std::string>() : "";
                                    if (!was_in_voice || old_chan != cid_new || old_gid != gid_new)
                                        self_joined = 1;
                                    snprintf(g_st.guild_id, sizeof(g_st.guild_id), "%s", gid_new.c_str());
                                    snprintf(g_st.channel_id, sizeof(g_st.channel_id), "%s", cid_new.c_str());
                                    g_voice_session_id = vsid;
                                    g_st.in_voice = 1;
                                    int ours = (vsid == g_session_id);
                                    slog("[gw] self joined voice guild=%s chan=%s vsid=%.8s ours=%d\n",
                                         gid_new.c_str(), cid_new.c_str(), vsid.c_str(), ours);
                                    if (g_waiting_voice_claim && ours) {
                                        g_waiting_voice_claim = 0;
                                        g_want_stream = 1;
                                    }
                                } else {
                                    if (was_in_voice) self_left = 1;
                                    g_st.in_voice = 0;
                                    g_st.guild_id[0] = '\0';
                                    g_st.channel_id[0] = '\0';
                                    g_voice_session_id.clear();
                                    g_waiting_voice_claim = 0;
                                    g_want_stop = 1;
                                    slog("[gw] self left voice -> stopping stream\n");
                                    if (g_watch.active) {
                                        g_watch.ended = 1;
                                        g_watch.ready = 0;
                                    }
                                }
                            }
                            apply_voice_state_locked(d, gid, &started_stream, &started_key, true);
                            if (g_watch.active && uid == g_watch.streamer_id && has_stream_field) {
                                bool same_stream = now_live && !sidnown.empty() &&
                                                   make_stream_key(gid, sidnown, uid) == g_watch.key;
                                if (!same_stream) {
                                    g_watch.ended = 1;
                                    g_watch.ready = 0;
                                }
                            }
                            pthread_mutex_unlock(&g_mtx);
                            if (self_joined) stream_sfx_play(STREAM_SFX_JOIN);
                            if (self_left) stream_sfx_play(STREAM_SFX_LEAVE);
                            if (!started_stream.empty()) {
                                slog("[watch] %s started streaming\n", started_stream.c_str());
                                stream_sfx_play(STREAM_SFX_STREAM_START);
                                stream_notify_stream_started(started_stream.c_str(), started_key.c_str());
                            }
                        } else if (evt == "STREAM_CREATE") {
                            std::string key = jstr(d, "stream_key");
                            pthread_mutex_lock(&g_mtx);
                            bool self = key.empty() || stream_key_is_self(key, g_st.user_id);
                            if (self) {
                                g_stream_key     = key;
                                persist_self_stream_key(g_stream_key);
                                g_rtc_server_id  = jstr(d, "rtc_server_id");
                                g_rtc_channel_id = jstr(d, "rtc_channel_id");
                                g_st.viewer_count = (d.contains("viewer_ids") && d["viewer_ids"].is_array())
                                                    ? (uint32_t)d["viewer_ids"].size() : 0;
                                g_have_stream_create = 1;
                            } else if (g_watch.active && key == g_watch.key) {
                                g_watch.rtc_server_id  = jstr(d, "rtc_server_id");
                                g_watch.rtc_channel_id = jstr(d, "rtc_channel_id");
                                g_watch.have_create = 1;
                                if (g_watch.have_server && !g_watch.endpoint.empty() &&
                                    !g_watch.token.empty())
                                    g_watch.ready = 1;
                                slog("[gw] watch STREAM_CREATE key=%s rtc_srv=%s rtc_ch=%s\n",
                                     key.c_str(), g_watch.rtc_server_id.c_str(),
                                     g_watch.rtc_channel_id.c_str());
                            }
                            pthread_mutex_unlock(&g_mtx);
                            slog("[gw] STREAM_CREATE key=%s rtc_srv=%s rtc_ch=%s\n",
                                 key.c_str(), jstr(d, "rtc_server_id").c_str(),
                                 jstr(d, "rtc_channel_id").c_str());
                        } else if (evt == "STREAM_UPDATE") {
                            std::string key = jstr(d, "stream_key");
                            pthread_mutex_lock(&g_mtx);
                            bool self = key.empty() || stream_key_is_self(key, g_st.user_id);
                            slog("[gw] STREAM_UPDATE key=%s self=%d viewer_ids=%d\n",
                                 key.c_str(), self ? 1 : 0,
                                 (d.contains("viewer_ids") && d["viewer_ids"].is_array())
                                     ? (int)d["viewer_ids"].size() : -1);
                            if (self && d.contains("viewer_ids") && d["viewer_ids"].is_array()) {
                                g_st.viewer_count = (uint32_t)d["viewer_ids"].size();
                            }
                            pthread_mutex_unlock(&g_mtx);
                        } else if (evt == "STREAM_SERVER_UPDATE") {
                            std::string key = jstr(d, "stream_key");
                            std::string endpoint = jstr(d, "endpoint");
                            std::string token = jstr(d, "token");
                            pthread_mutex_lock(&g_mtx);
                            bool self = key.empty() || stream_key_is_self(key, g_st.user_id);
                            if (self) {
                                g_stream_endpoint = endpoint;
                                g_stream_token    = token;
                                if (!g_stream_endpoint.empty() && !g_stream_token.empty()) {
                                    g_have_stream_server = 1;
                                }
                            } else if (g_watch.active && key == g_watch.key) {
                                g_watch.endpoint = endpoint;
                                g_watch.token = token;
                                g_watch.have_server = !endpoint.empty() && !token.empty();
                                if (g_watch.have_create && g_watch.have_server) g_watch.ready = 1;
                                slog("[gw] watch STREAM_SERVER_UPDATE endpoint=%s\n", endpoint.c_str());
                            }
                            pthread_mutex_unlock(&g_mtx);
                            slog("[gw] STREAM_SERVER_UPDATE key=%s endpoint=%s\n",
                                 key.c_str(), endpoint.c_str());
                        } else if (evt == "STREAM_DELETE") {
                            std::string reason = jstr(d, "reason");
                            std::string key = jstr(d, "stream_key");
                            int stream_ended = 0;
                            slog("[gw] STREAM_DELETE reason=%s\n", reason.c_str());
                            pthread_mutex_lock(&g_mtx);
                            bool self = key.empty() || stream_key_is_self(key, g_st.user_id);
                            if (self) {
                                stream_ended = 1;
                                g_stream_stop.store(1);
                                g_stream_key.clear();
                                clear_persisted_self_stream_key();
                                g_st.viewer_count = 0;
                                if (!g_stream_thr_running) {
                                    g_st.state = STREAM_STATE_ERROR;
                                    snprintf(g_st.last_error, sizeof(g_st.last_error),
                                             "Stream closed by Discord (%s)",
                                             reason.empty() ? "unknown" : reason.c_str());
                                }
                            } else if (g_watch.active && key == g_watch.key) {
                                watch_mark_deleted_locked(reason);
                            }
                            if (!self && !key.empty()) {
                                auto sit = g_streams.find(key);
                                if (sit != g_streams.end() && g_st.in_voice &&
                                    sit->second.guild_id == std::string(g_st.guild_id) &&
                                    sit->second.channel_id == std::string(g_st.channel_id))
                                    stream_ended = 1;
                            }
                            if (!key.empty()) {
                                g_streams.erase(key);
                            }
                            pthread_mutex_unlock(&g_mtx);
                            if (stream_ended) stream_sfx_play(STREAM_SFX_STREAM_END);
                        }
                    }
                }
            }
            free(buf);
        }

        pthread_mutex_lock(&g_mtx);
        g_main_ws = NULL;
        g_st.gw_connected = 0;
        pthread_mutex_unlock(&g_mtx);
        stream_ws_close(ws);
        gw_shell_set_state(0, 0);

        /* 4004 = Authentication failed: the token was revoked (e.g. the user logged
         * out of the Discord session it came from). Retrying can never succeed, so
         * ask for a fresh sign-in on the next launch instead. */
        if (gw_close == 4004) {
            /* A duplicate session can produce 4004 even when the token itself
             * is still valid. Do not destroy the saved sign-in until Discord's
             * REST API agrees that the token is invalid. */
            char *probe_body = nullptr;
            int probe = discord_api_get("/api/v9/users/@me", &probe_body, 64 * 1024);
            free(probe_body);
            if (probe == 200) {
                slog("[gw] gateway 4004 but REST token check succeeded; treating as session conflict\n");
                can_resume = false;
                resume_host.clear();
                pthread_mutex_lock(&g_mtx);
                snprintf(g_st.last_error, sizeof(g_st.last_error),
                         "Discord gateway session conflict; reconnecting...");
                pthread_mutex_unlock(&g_mtx);
                if (g_quit.load()) break;
                gw_sleep(auth_conflict_ms + rand_ms(0, 1000));
                if (auth_conflict_ms < 60000) auth_conflict_ms = auth_conflict_ms * 2 > 60000 ? 60000 : auth_conflict_ms * 2;
                continue;
            }
            if (probe != 401 && probe != 403) {
                slog("[gw] gateway 4004 but REST token check was inconclusive (status=%d); retrying\n", probe);
                can_resume = false;
                resume_host.clear();
                if (g_quit.load()) break;
                gw_sleep(auth_conflict_ms + rand_ms(0, 1000));
                if (auth_conflict_ms < 60000) auth_conflict_ms = auth_conflict_ms * 2 > 60000 ? 60000 : auth_conflict_ms * 2;
                continue;
            }
            int fd = open(REAUTH_PATH, O_WRONLY | O_CREAT | O_TRUNC, 0600);
            if (fd >= 0) close(fd);
            g_reauth.store(1);
            pthread_mutex_lock(&g_mtx);
            snprintf(g_st.last_error, sizeof(g_st.last_error),
                     "Discord sign-in expired. Sign in again with the QR code.");
            pthread_mutex_unlock(&g_mtx);
            slog("[gw] token rejected by Discord (4004, REST %d) — opening sign-in\n", probe);
            dng_notify("Discord NG: your Discord sign-in expired. Scan the QR code to sign in again.");
            break;
        }
        /* 4007 invalid seq, 4009 session timed out, 4010+ fatal: start a new session. */
        if (gw_close == 4007 || gw_close == 4009 || gw_close >= 4010) can_resume = false;
        resume_seq = last_seq;

        if (g_quit.load()) break;
        if (retry_ms) {
            gw_sleep(retry_ms);
        } else if (got_ready) {
            gw_sleep(rand_ms(500, 1500)); /* a working session dropped: come back quickly */
        } else {
            gw_sleep(backoff_ms + rand_ms(0, 1000));
            backoff_ms = backoff_ms * 2 > 60000 ? 60000 : backoff_ms * 2;
        }
    }
    return NULL;
}

/* ---- Public C API ---- */
extern "C" int stream_gw_start(void) {
    std::string user;
    if (load_discord_token(g_token, user) != 0) {
        slog("[gw] ERROR: no Discord token in vault.bin or token.txt\n");
        pthread_mutex_lock(&g_mtx);
        snprintf(g_st.last_error, sizeof(g_st.last_error),
                 "No Discord token found (log in with ps5-discord-ng first)");
        pthread_mutex_unlock(&g_mtx);
        return -1;
    }
    pthread_mutex_lock(&g_mtx);
    memset(&g_st, 0, sizeof(g_st));
    g_st.state = STREAM_STATE_IDLE;
    snprintf(g_st.username, sizeof(g_st.username), "%s", user.c_str());
    g_session_id.clear();
    g_voice_session_id.clear();
    g_stream_key.clear();
    g_streams.clear();
    g_user_names.clear();
    g_watch = stream_watch_state();
    g_system_ui.store(-1);
    g_system_ui_seen.store(0);
    g_system_ui_ms.store(0);
    g_dd_last_watch_sc_seq = 0;
    g_dd_last_watch_ssu_seq = 0;
    g_dd_last_watch_delete_seq = 0;
    g_dd_last_watch_update_seq = 0;
    g_dd_last_self_viewers = 0;
    g_want_stream = 0;
    g_want_stop = 0;
    pthread_mutex_unlock(&g_mtx);

    g_stream_stop.store(0);
    g_quit.store(0);
    if (pthread_create(&g_gw_thr, NULL, main_gw_thread, NULL) == 0) {
        g_gw_thr_started = 1;
        return 0;
    }
    return -1;
}

extern "C" void stream_gw_stop_all(void) {
    g_stream_stop.store(1);
    g_quit.store(1);
    if (g_gw_thr_started) {
        pthread_join(g_gw_thr, NULL);
        g_gw_thr_started = 0;
    }
    pthread_mutex_lock(&g_mtx);
    if (g_watch.active) {
        g_watch.error = 1;
        g_watch.error_msg = "Discord gateway stopped";
        g_watch.ready = 0;
    }
    pthread_mutex_unlock(&g_mtx);
}

extern "C" int stream_gw_request_start(uint32_t width, uint32_t height, uint32_t fps, uint32_t bitrate) {
    pthread_mutex_lock(&g_mtx);
    if (!g_st.gw_connected) {
        snprintf(g_st.last_error, sizeof(g_st.last_error), "Not connected to Discord Gateway");
        pthread_mutex_unlock(&g_mtx);
        return -1;
    }
    if (!g_st.in_voice) {
        snprintf(g_st.last_error, sizeof(g_st.last_error), "Join a Discord voice channel first!");
        pthread_mutex_unlock(&g_mtx);
        return -1;
    }
    if (g_stream_thr_running || g_st.state == STREAM_STATE_CONNECTING) {
        /* Already live or starting: a second STREAM_CREATE would make us lose
         * track of Discord's answer to the first. */
        pthread_mutex_unlock(&g_mtx);
        return 0;
    }
    g_req_cfg.width = width ? width : 1280;
    g_req_cfg.height = height ? height : 720;
    g_req_cfg.fps = fps ? fps : 30;
    g_req_cfg.bitrate = bitrate ? bitrate : 5000000;
    g_req_cfg.audio_bps = 128000;
    if (g_stream_key.empty() && g_st.user_id[0]) {
        if (bridge_is_ready()) {
            dd_bridge_ctx bctx;
            if (bridge_read(&bctx) == 0 && bctx.sc_stream_key[0] &&
                stream_key_is_self(bctx.sc_stream_key, g_st.user_id)) {
                g_stream_key = bctx.sc_stream_key;
                slog("[gw] bridge has previous self stream -> cleanup first\n");
            }
        }
        if (g_stream_key.empty()) {
            std::string pending = load_persisted_self_stream_key();
            if (!pending.empty() && stream_key_is_self(pending, g_st.user_id)) {
                g_stream_key = pending;
                slog("[gw] pending self stream key from previous run -> cleanup first\n");
            } else if (!pending.empty()) {
                clear_persisted_self_stream_key();
            }
        }
    }
    g_want_stream = 1;
    g_want_stop = 0;
    g_stream_retry_cnt = 0;
    pthread_mutex_unlock(&g_mtx);
    return 0;
}

extern "C" void stream_gw_set_controller_focus(uint32_t app_id) {
    uint32_t prev = g_ctrl_app.exchange(app_id);
    if (prev != app_id) {
        g_ctrl_seq.fetch_add(1);
        pad_monitor_menu_clear();
        slog("[gw] controller focus app=%#x (was %#x)\n", app_id, prev);
    }
}

extern "C" uint32_t stream_gw_controller_focus_seq(void) {
    return g_ctrl_seq.load();
}

extern "C" uint32_t stream_gw_controller_focus_app(void) {
    return g_ctrl_app.load();
}

extern "C" uint32_t stream_gw_game_app_id(void) {
    return g_game_app.load();
}

extern "C" int stream_gw_system_ui_state(void) {
    uint64_t seen_ms = g_system_ui_ms.load();
    uint64_t now = seen_ms ? now_ms() : 0;
    if (!seen_ms || now - seen_ms > 1500) return -1;
    return g_system_ui.load();
}

extern "C" int stream_gw_system_ui_seen(void) {
    return g_system_ui_seen.load();
}

extern "C" int stream_gw_request_call_sync(const char *channel_id) {
    if (!channel_id || !channel_id[0]) return -1;
    size_t n = strlen(channel_id);
    if (n > 24) return -1;
    for (size_t i = 0; i < n; i++) {
        if (channel_id[i] < '0' || channel_id[i] > '9') return -1;
    }
    pthread_mutex_lock(&g_mtx);
    g_call_sync_channel = channel_id;
    g_call_sync_pending = 1;
    pthread_mutex_unlock(&g_mtx);
    slog("[gw] CALL_CONNECT requested channel=%s\n", channel_id);
    return 0;
}
extern "C" void stream_gw_set_user_logged_in(int logged_in) {
    if (g_user_away.exchange(logged_in ? 0 : 1) != (logged_in ? 0 : 1))
        slog("[presence] PS5 user logged %s\n", logged_in ? "in" : "out (rest mode?) -> no game shown");
}

extern "C" void stream_gw_set_home_stream(int on) {
    g_home_stream.store(on ? 1 : 0);
    slog("[stream] Home screen streaming %s\n", on ? "on" : "off");
}

extern "C" int stream_gw_get_home_stream(void) {
    return g_home_stream.load();
}

extern "C" void stream_gw_set_voice_clips(int on) {
    uint32_t v = on ? 1u : 0u;
    g_voice_clips.store((int)v);
    pthread_mutex_lock(&g_mtx);
    int pid = g_dd_pid;
    uint64_t cave = g_dd_cave;
    pthread_mutex_unlock(&g_mtx);
    if (pid > 0 && cave) {
        ps5_bridge_write(pid, (uintptr_t)(cave + 0x540u), &v, sizeof(v));
    }
    slog("[audio] Include voice chat in video clips %s\n", v ? "on" : "off");
}

extern "C" int stream_gw_get_voice_clips(void) {
    return g_voice_clips.load();
}

extern "C" void stream_gw_request_stop(void) {
    pthread_mutex_lock(&g_mtx);
    g_want_stop = 1;
    g_stream_retry_cnt = 0;
    g_stream_stop.store(1);
    if (g_st.state == STREAM_STATE_LIVE || g_st.state == STREAM_STATE_CONNECTING)
        g_st.state = STREAM_STATE_STOPPING;
    pthread_mutex_unlock(&g_mtx);
}

extern "C" void stream_gw_get_status(stream_status_t *out) {
    uint64_t now = now_ms();
    pthread_mutex_lock(&g_mtx);
    *out = g_st;
    out->vc_bridge_ready = (g_vc_last_poll_ms != 0 && now >= g_vc_last_poll_ms &&
                            (now - g_vc_last_poll_ms) < 5000) ? 1 : 0;
    pthread_mutex_unlock(&g_mtx);
}

extern "C" void stream_gw_set_daemon_bridge(int dd_pid, uint64_t dd_cave) {
    char self_uid[32] = {0};
    pthread_mutex_lock(&g_mtx);
    g_dd_pid = dd_pid;
    g_dd_cave = dd_cave;
    if (dd_pid <= 0 || dd_cave == 0) {
        g_dd_last_sc_seq = 0;
        g_dd_last_ssu_seq = 0;
        g_dd_last_watch_sc_seq = 0;
        g_dd_last_watch_ssu_seq = 0;
    g_dd_last_watch_delete_seq = 0;
    g_dd_last_watch_update_seq = 0;
    g_dd_last_self_viewers = 0;
        if (g_watch.active) {
            g_watch.error = 1;
            g_watch.error_msg = "Voice bridge stopped";
            g_watch.ready = 0;
        }
    } else {
        bridge_write_self_user_locked(g_st.user_id);
    }
    memcpy(self_uid, g_st.user_id, sizeof(self_uid) - 1);
    pthread_mutex_unlock(&g_mtx);
    slog("[bridge] daemon bridge %s (pid=%d cave=%#lx self=%s)\n",
         (dd_pid > 0 && dd_cave) ? "ARMED" : "CLEARED", dd_pid, (unsigned long)dd_cave, self_uid);
}

extern "C" int stream_gw_refresh_channels(void) {
    static uint64_t last_refresh_ms = 0;
    static int refreshing = 0;
    pthread_mutex_lock(&g_mtx);
    uint64_t now = now_ms();
    if (refreshing || (last_refresh_ms && now >= last_refresh_ms &&
                       now - last_refresh_ms < 15000)) {
        pthread_mutex_unlock(&g_mtx);
        return 0;
    }
    refreshing = 1;
    pthread_mutex_unlock(&g_mtx);

    refresh_private_channels_from_rest();
    refresh_guilds_from_rest();

    pthread_mutex_lock(&g_mtx);
    refreshing = 0;
    last_refresh_ms = now_ms();
    pthread_mutex_unlock(&g_mtx);
    return 0;
}

extern "C" int stream_gw_get_channels_json_alloc(char **out) {
    if (!out) return -1;
    *out = nullptr;
    json j = {{"guilds", json::array()}, {"dms", json::array()}};
    pthread_mutex_lock(&g_mtx);
    for (const auto &g : g_guilds) {
        json jg = {{"id", g.id}, {"name", g.name}, {"channels", json::array()}};
        for (const auto &c : g.channels) {
            jg["channels"].push_back({{"id", c.id}, {"name", c.name}, {"cat", c.cat_name}});
        }
        j["guilds"].push_back(std::move(jg));
    }
    for (const auto &d : g_dms) {
        j["dms"].push_back({{"id", d.id}, {"name", d.name}, {"type", d.type}});
    }
    pthread_mutex_unlock(&g_mtx);
    std::string s = j.dump();
    if (s.size() > 8u * 1024u * 1024u) return -1;
    char *buf = (char *)malloc(s.size() + 1);
    if (!buf) return -1;
    memcpy(buf, s.c_str(), s.size() + 1);
    *out = buf;
    return (int)s.size();
}

extern "C" uint32_t stream_gw_request_vc_join(const char *guild_id, const char *channel_id) {
    if (!channel_id || !channel_id[0]) return 0;
    pthread_mutex_lock(&g_mtx);
    g_vc_cmd_seq++;
    g_vc_cmd_action = "join";
    g_vc_cmd_guild = guild_id ? guild_id : "";
    g_vc_cmd_channel = channel_id;
    uint32_t seq = g_vc_cmd_seq;
    pthread_mutex_unlock(&g_mtx);
    slog("[vc] web join queued seq=%u guild=%s chan=%s\n", seq, guild_id ? guild_id : "", channel_id);
    return seq;
}

extern "C" uint32_t stream_gw_request_vc_leave(void) {
    pthread_mutex_lock(&g_mtx);
    g_vc_cmd_seq++;
    g_vc_cmd_action = "leave";
    g_vc_cmd_guild.clear();
    g_vc_cmd_channel.clear();
    uint32_t seq = g_vc_cmd_seq;
    pthread_mutex_unlock(&g_mtx);
    slog("[vc] web leave queued seq=%u\n", seq);
    return seq;
}

extern "C" int stream_gw_get_vc_cmd_json(char *out, size_t cap) {
    if (!out || cap < 16) return -1;
    uint64_t now = now_ms();
    pthread_mutex_lock(&g_mtx);
    g_vc_last_poll_ms = now;
    json j = {
        {"seq", g_vc_cmd_seq},
        {"action", g_vc_cmd_action},
        {"guild_id", g_vc_cmd_guild},
        {"channel_id", g_vc_cmd_channel}
    };
    pthread_mutex_unlock(&g_mtx);
    std::string s = j.dump();
    if (s.size() >= cap) return -1;
    memcpy(out, s.c_str(), s.size() + 1);
    return (int)s.size();
}

extern "C" void stream_gw_ack_vc_cmd(uint32_t seq, int ok, const char *err) {
    pthread_mutex_lock(&g_mtx);
    if (seq == g_vc_cmd_seq) {
        g_vc_cmd_action.clear();
        g_vc_cmd_guild.clear();
        g_vc_cmd_channel.clear();
    }
    if (ok) {
        g_st.last_error[0] = '\0';
    } else if (err && err[0]) {
        snprintf(g_st.last_error, sizeof(g_st.last_error), "Voice action failed: %s", err);
    }
    pthread_mutex_unlock(&g_mtx);
    slog("[vc] ShellUI ack seq=%u ok=%d%s%s\n", seq, ok, (err && err[0]) ? " err=" : "", (err && err[0]) ? err : "");
}

extern "C" int stream_gw_get_chat_toasts_json(char *out, size_t cap) {
    if (!out || cap < 4) return -1;
    uint64_t now = now_ms();
    json arr = json::array();
    pthread_mutex_lock(&g_mtx);
    auto it = g_chat_toasts.begin();
    while (it != g_chat_toasts.end()) {
        if (now > it->ts_ms && (now - it->ts_ms) > 8000ULL) {
            it = g_chat_toasts.erase(it);
        } else {
            arr.push_back({
                {"id", it->id},
                {"author", it->author},
                {"avatar", it->avatar},
                {"text", it->text},
                {"dm", it->dm ? true : false}
            });
            ++it;
        }
    }
    pthread_mutex_unlock(&g_mtx);
    std::string s = arr.dump();
    if (s.size() >= cap) {
        if (cap >= 3) { out[0] = '['; out[1] = ']'; out[2] = '\0'; return 2; }
        return -1;
    }
    memcpy(out, s.c_str(), s.size() + 1);
    return (int)s.size();
}

/* ---- Watching other users' streams ---- */

extern "C" int stream_gw_watch_begin(const char *stream_key) {
    if (!stream_key || !stream_key[0] || strlen(stream_key) >= 128) return -1;
    if (strncmp(stream_key, "guild:", 6) != 0 && strncmp(stream_key, "call:", 5) != 0)
        return -1;
    for (const char *p = stream_key; *p; p++) {
        unsigned char c = (unsigned char)*p;
        if (c < 0x20 || c >= 0x7f) return -1;
    }

    pthread_mutex_lock(&g_mtx);
    if (!g_st.gw_connected || !g_st.in_voice) {
        pthread_mutex_unlock(&g_mtx);
        return -1;
    }
    if (g_watch.active) {
        if (!g_watch.stop_pending) {
            /* Take over: let the main loop send OP 19 for the previous watch. */
            g_watch.stop_pending = 1;
        }
        pthread_mutex_unlock(&g_mtx);
        return -2;
    }

    std::string key(stream_key);
    g_watch = stream_watch_state();
    g_watch.active = 1;
    g_watch.key = key;
    g_watch.streamer_id = stream_key_owner(key);
    g_watch.self_user_id = g_st.user_id;
    g_watch.session_id = g_voice_session_id.empty() ? g_session_id : g_voice_session_id;
    g_watch.send_pending = 1;
    g_watch.send_deadline_ms = now_ms() + 15000;
    if (g_dd_pid > 0 && g_dd_cave) bridge_set_watch_key_locked(key);
    std::string streamer = g_watch.streamer_id;
    int bridge = (g_voice_session_id != g_session_id) ? 1 : 0;
    pthread_mutex_unlock(&g_mtx);

    slog("[watch] begin key=%s streamer=%s bridge=%d\n",
         key.c_str(), streamer.c_str(), bridge);
    return 0;
}

extern "C" void stream_gw_watch_cancel(void) {
    pthread_mutex_lock(&g_mtx);
    if (g_watch.active) g_watch.stop_pending = 1;
    pthread_mutex_unlock(&g_mtx);
}

extern "C" int stream_gw_watch_get(stream_watch_creds_t *out) {
    if (!out) return -1;
    memset(out, 0, sizeof(*out));
    pthread_mutex_lock(&g_mtx);
    int state = 0;
    if (g_watch.active) {
        if (g_watch.error) state = 4;
        else if (g_watch.ended) state = 3;
        else if (g_watch.ready) state = 2;
        else state = 1;
    }
    out->state = state;
    snprintf(out->key, sizeof(out->key), "%s", g_watch.key.c_str());
    snprintf(out->streamer_id, sizeof(out->streamer_id), "%s", g_watch.streamer_id.c_str());
    snprintf(out->self_user_id, sizeof(out->self_user_id), "%s", g_watch.self_user_id.c_str());
    snprintf(out->session_id, sizeof(out->session_id), "%s", g_watch.session_id.c_str());
    snprintf(out->rtc_server_id, sizeof(out->rtc_server_id), "%s", g_watch.rtc_server_id.c_str());
    snprintf(out->rtc_channel_id, sizeof(out->rtc_channel_id), "%s", g_watch.rtc_channel_id.c_str());
    snprintf(out->endpoint, sizeof(out->endpoint), "%s", g_watch.endpoint.c_str());
    snprintf(out->token, sizeof(out->token), "%s", g_watch.token.c_str());
    snprintf(out->error, sizeof(out->error), "%s", g_watch.error_msg.c_str());
    pthread_mutex_unlock(&g_mtx);
    return state;
}

extern "C" int stream_gw_take_reauth(void) {
    return g_reauth.exchange(0);
}

extern "C" int stream_gw_get_streams_json_alloc(char **out) {
    if (!out) return -1;
    *out = nullptr;
    json j = json::object();
    pthread_mutex_lock(&g_mtx);
    j["guild_id"] = g_st.guild_id;
    j["channel_id"] = g_st.channel_id;
    j["in_voice"] = g_st.in_voice ? true : false;
    j["watch_key"] = g_watch.active ? g_watch.key : "";
    j["watch_state"] = g_watch.active ? (g_watch.error ? 4 : (g_watch.ended ? 3 : (g_watch.ready ? 2 : 1))) : 0;
    j["watch_error"] = g_watch.error_msg;
    j["native_available"] = stream_native_available() ? true : false;
    j["native_pip"] = stream_pip_native_active() ? true : false;

    std::vector<const watched_stream *> list;
    for (const auto &kv : g_streams) {
        const watched_stream &s = kv.second;
        if (!g_st.user_id[0] || s.user_id != g_st.user_id) list.push_back(&s);
    }
    std::sort(list.begin(), list.end(), [](const watched_stream *a, const watched_stream *b) {
        if (a->channel_id != b->channel_id) return a->channel_id < b->channel_id;
        return a->name < b->name;
    });

    json arr = json::array();
    for (const watched_stream *s : list) {
        bool current = g_st.in_voice && s->channel_id == g_st.channel_id &&
                       s->guild_id == g_st.guild_id;
        arr.push_back({
            {"key", s->key},
            {"user_id", s->user_id},
            {"name", s->name},
            {"guild_id", s->guild_id},
            {"channel_id", s->channel_id},
            {"current", current}
        });
    }
    j["streams"] = std::move(arr);
    pthread_mutex_unlock(&g_mtx);

    std::string s = j.dump();
    if (s.size() > 8u * 1024u * 1024u) return -1;
    char *buf = (char *)malloc(s.size() + 1);
    if (!buf) return -1;
    memcpy(buf, s.c_str(), s.size() + 1);
    *out = buf;
    return (int)s.size();
}

extern "C" int stream_gw_get_current_stream(char *key, size_t keycap,
                                            char *name, size_t namecap) {
    if (key && keycap) key[0] = '\0';
    if (name && namecap) name[0] = '\0';
    int found = 0;
    pthread_mutex_lock(&g_mtx);
    for (const auto &kv : g_streams) {
        const watched_stream &s = kv.second;
        if (!g_st.user_id[0] || s.user_id == g_st.user_id) continue;
        if (!g_st.in_voice || s.channel_id != g_st.channel_id ||
            s.guild_id != g_st.guild_id) continue;
        if (key && keycap) snprintf(key, keycap, "%s", s.key.c_str());
        if (name && namecap) snprintf(name, namecap, "%s", s.name.c_str());
        found = 1;
        break;
    }
    pthread_mutex_unlock(&g_mtx);
    return found;
}

extern "C" int stream_gw_get_stream_name(const char *stream_key, char *out, size_t cap) {
    if (!stream_key || !out || cap == 0) return -1;
    out[0] = '\0';
    pthread_mutex_lock(&g_mtx);
    auto it = g_streams.find(stream_key);
    std::string name;
    if (it != g_streams.end()) name = it->second.name;
    else {
        std::string uid = stream_key_owner(stream_key);
        if (!uid.empty()) name = display_name_locked(uid);
    }
    snprintf(out, cap, "%s", name.c_str());
    pthread_mutex_unlock(&g_mtx);
    return name.empty() ? -1 : 0;
}

extern "C" int stream_gw_get_live_names_json_alloc(char **out) {
    if (!out) return -1;
    *out = nullptr;
    json arr = json::array();
    pthread_mutex_lock(&g_mtx);
    int count = 0;
    for (const auto &kv : g_streams) {
        const watched_stream &s = kv.second;
        if (!g_st.in_voice || s.channel_id != g_st.channel_id || s.guild_id != g_st.guild_id)
            continue;
        if (g_st.user_id[0] && s.user_id == g_st.user_id) continue;
        if (count++ >= 6) break;
        arr.push_back(s.name);
    }
    pthread_mutex_unlock(&g_mtx);
    std::string str = arr.dump();
    char *buf = (char *)malloc(str.size() + 1);
    if (!buf) return -1;
    memcpy(buf, str.c_str(), str.size() + 1);
    *out = buf;
    return (int)str.size();
}
