#include "stream_notify.h"
#include "stream_http.h"
#include "stream_log.h"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <sys/stat.h>
#include <unistd.h>

#ifndef SCE_NOTIFICATION_LOCAL_USER_ID_SYSTEM
#define SCE_NOTIFICATION_LOCAL_USER_ID_SYSTEM 0xFE
#endif

extern "C" {
int sceNotificationSend(int userId, int isLogged, const char *payload);
extern const unsigned char dng_notify_icon[];
extern const unsigned char dng_notify_icon_end[];
}

namespace {

int g_native_notify_enabled = 1;

int ensure_icon() {
    static int state = 0; /* 0 unknown, 1 ready, -1 unavailable */
    if (state) return state > 0;
    const char *dir = "/user/data/notifi";
    const char *path = "/user/data/notifi/dng_discord.png";
    mkdir("/user/data", 0755);
    mkdir(dir, 0755);
    size_t len = (size_t)(dng_notify_icon_end - dng_notify_icon);
    FILE *fp = fopen(path, "wb");
    bool ok = fp && len > 0 && fwrite(dng_notify_icon, 1, len, fp) == len;
    if (fp) fclose(fp);
    state = ok ? 1 : -1;
    if (!ok) slog("[notify] could not write icon %s\n", path);
    return state > 0;
}

void fallback_debug(const char *name) {
    dng_notify("%s started streaming", name);
}

} // namespace

extern "C" void stream_notify_stream_started(const char *name, const char *stream_key) {
    if (!name || !*name) return;
    /* Diagnostic escape hatch: keep the notification code itself out of the
     * picture while isolating a ShellUI crash without rebuilding. */
    if (access("/data/discord-ng/disable_native_notifications", F_OK) == 0) {
        static int logged;
        if (!logged) {
            logged = 1;
            slog("[notify] native stream notifications disabled by marker\n");
        }
        return;
    }
    if (!__atomic_load_n(&g_native_notify_enabled, __ATOMIC_RELAXED)) return;
    if (!stream_key || !*stream_key || strlen(name) > 128) {
        fallback_debug(name);
        return;
    }

    char token_full[24] = {0}, token_pip[24] = {0};
    int have_full = (stream_http_notify_token_create(stream_key, token_full,
                                                     sizeof(token_full)) == 0 &&
                     token_full[0]);
    int have_pip = (stream_http_notify_token_create(stream_key, token_pip,
                                                    sizeof(token_pip)) == 0 &&
                    token_pip[0]);
    int have_icon = ensure_icon();
    char payload[8192];
    if (stream_notify_build_json(name, stream_key, have_full ? token_full : "",
                                 have_pip ? token_pip : "", have_icon,
                                 payload, sizeof(payload)) != 0) {
        fallback_debug(name);
        return;
    }

    int rc = sceNotificationSend(SCE_NOTIFICATION_LOCAL_USER_ID_SYSTEM, 1, payload);
    if (rc != 0) {
        slog("[notify] native stream notification failed: %#x (%s)\n", rc, name);
        fallback_debug(name);
    } else {
        slog("[notify] native stream notification %s\n", name);
    }
}

extern "C" void stream_notify_set_enabled(int on) {
    __atomic_store_n(&g_native_notify_enabled, on ? 1 : 0, __ATOMIC_RELAXED);
}
