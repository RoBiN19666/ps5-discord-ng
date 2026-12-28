#include "pad_monitor.h"
#include "stream_log.h"

#include <pthread.h>
#include <stdbool.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

typedef struct {
    uint32_t buttons;
    uint8_t lx, ly, rx, ry, l2, r2;
    uint8_t reserved[66];
    int32_t connected;
    uint64_t timestamp_us;
    uint8_t extension[16];
    uint8_t connected_count;
    uint8_t remaining[15];
} pad_sample_t;

_Static_assert(sizeof(pad_sample_t) == 120, "PS5 pad sample layout");

extern int scePadInit(void);
extern int scePadOpen(int32_t user_id, int32_t port_type, int32_t index, const void *params);
extern int scePadRead(int32_t handle, void *samples, int32_t count);
extern int scePadClose(int32_t handle);
extern int sceUserServiceInitialize(const void *params);
extern int sceUserServiceGetInitialUser(int32_t *user_id);
extern int sceShellCoreUtilGetUIStatus(unsigned long long *status);
extern int sceShellCoreUtilIsImposeScreenOverlaid(void);
typedef struct {
    int32_t event_type;
    uint8_t data[8192];
} system_service_event_t;
extern int sceSystemServiceReceiveEvent(system_service_event_t *event);
extern int sceLncUtilInitialize(void);
extern int sceLncUtilGetAppId(const char *titleId);
extern int sceLncUtilIsAppLaunched(const char *titleId, bool *launched);
extern int sceLncUtilGetAppTitleId(int32_t appId, char *titleId);
extern int sceLncUtilKillApp(uint32_t appId);
extern int sceShellCoreUtilRequestRebootApp(int32_t appId);
typedef struct {
    uint32_t option;
    int32_t user_id;
} shell_core_launch_by_uri_param_t;
extern int sceShellCoreUtilLaunchByUri(const char *uri, const shell_core_launch_by_uri_param_t *param);

#define PS_BUTTON_BIT 0x00010000u

static atomic_uint g_ps_seq;
static atomic_int g_ps_menu_open;
static atomic_uint g_last_buttons;
static atomic_int g_running;
static pthread_t g_thread;
static int g_thread_started;

static void pad_sleep_ms(int ms) {
    struct timespec ts;
    ts.tv_sec = ms / 1000;
    ts.tv_nsec = (long)(ms % 1000) * 1000000L;
    nanosleep(&ts, NULL);
}

static void probe_ui_status(void) {
    static int logged = 0;
    static unsigned long long last_ui = 0;
    static int last_impose = -1;
    unsigned long long ui = 0;
    int urc = sceShellCoreUtilGetUIStatus(&ui);
    int imp = sceShellCoreUtilIsImposeScreenOverlaid();
    if (!logged || ui != last_ui || imp != last_impose) {
        logged = 1;
        last_ui = ui;
        last_impose = imp;
        slog("[ui64] rc=%d status=%#llx impose=%d\n", urc, ui, imp);
    }
}

static void probe_system_event(void) {
    static int logged_type = -1;
    system_service_event_t ev;
    memset(&ev, 0, sizeof(ev));
    int rc = sceSystemServiceReceiveEvent(&ev);
    if (rc != 0) {
        if (logged_type == -1) {
            logged_type = -2;
            slog("[psbtn] receive rc=%d\n", rc);
        }
        return;
    }
    if (ev.event_type == logged_type) return;
    logged_type = ev.event_type;
    slog("[psbtn] event type=%#x d0=%02x %02x %02x %02x d8=%02x %02x %02x %02x\n",
         ev.event_type, ev.data[0], ev.data[1], ev.data[2], ev.data[3],
         ev.data[8], ev.data[9], ev.data[10], ev.data[11]);
    if (ev.event_type == 0x20000001) {
        int menu = atomic_load(&g_ps_menu_open) ? 0 : 1;
        atomic_store(&g_ps_menu_open, menu);
        atomic_fetch_add(&g_ps_seq, 1);
        slog("[psbtn] toggle menu=%d\n", menu);
    }
}

static void probe_lnc_apps(void) {
    static int initialized = 0;
    static int logged = 0;
    static int last_40036 = -1, last_40297 = -1;
    if (!initialized) {
        initialized = 1;
        int irc = sceLncUtilInitialize();
        int aid = sceLncUtilGetAppId("NPXS40036");
        char t1[16] = {0}, t2[16] = {0};
        int r1 = sceLncUtilGetAppTitleId(0x2007, t1);
        int r2 = sceLncUtilGetAppTitleId(0x6007, t2);
        slog("[lnc] init=%d 40036_id=%d 2007=%s(%d) 6007=%s(%d)\n",
             irc, aid, t1, r1, t2, r2);
    }
    bool a = false, b = false;
    int rca = sceLncUtilIsAppLaunched("NPXS40036", &a);
    int rcb = sceLncUtilIsAppLaunched("NPXS40297", &b);
    int va = (rca == 0) ? (a ? 1 : 0) : -1;
    int vb = (rcb == 0) ? (b ? 1 : 0) : -1;
    if (!logged || va != last_40036 || vb != last_40297) {
        logged = 1;
        last_40036 = va;
        last_40297 = vb;
        slog("[lnc] 40036=%d(rc=%d) 40297=%d(rc=%d)\n", va, rca, vb, rcb);
    }
}

int pad_monitor_restart_control_center(void) {
    sceLncUtilInitialize();
    int32_t id = sceLncUtilGetAppId("NPXS40036");
    if (id < 0) id = 0x2007;
    char title[16] = {0};
    int rc = sceLncUtilGetAppTitleId(id, title);
    if (rc != 0 || strcmp(title, "NPXS40036") != 0) {
        slog("[lnc] restart action-cards refused id=%d title=%s rc=%d\n", id, title, rc);
        return -1;
    }
    rc = sceShellCoreUtilRequestRebootApp(id);
    slog("[lnc] request reboot action-cards id=%d rc=%d\n", id, rc);
    if (rc != 0) {
        rc = sceLncUtilKillApp((uint32_t)id);
        slog("[lnc] kill action-cards id=%d rc=%d\n", id, rc);
    }
    return rc;
}

int pad_monitor_launch_uri(const char *uri) {
    shell_core_launch_by_uri_param_t param;
    memset(&param, 0, sizeof(param));
    param.option = 0;
    param.user_id = -1;
    int rc = sceShellCoreUtilLaunchByUri(uri, &param);
    slog("[lnc] launch %s rc=%d opt=%u user=%d\n", uri, rc, param.option, param.user_id);
    return rc;
}

int pad_monitor_launch_voice_overlay(void) {
    return pad_monitor_launch_uri("psgm:play?id=NPXS40297");
}

static void *pad_thread(void *arg) {
    (void)arg;
    int32_t user = -1;
    int handle = -1;
    int logged_ps = 0, logged_no_pad = 0;
    int have_prev = 0;
    uint32_t prev = 0;

    /* Let the coalesced ShellUI reinstall settle before touching the pad. */
    pad_sleep_ms(10000);

    int pad_init_rc = scePadInit();
    int user_init_rc = sceUserServiceInitialize(NULL);
    int initial_rc = sceUserServiceGetInitialUser(&user);
    slog("[pad] init=%d user_init=%d initial_user=%d rc=%d\n",
         pad_init_rc, user_init_rc, (int)user, initial_rc);

    while (atomic_load(&g_running)) {
        probe_ui_status();
        probe_system_event();
        probe_lnc_apps();
        if (handle < 0) {
            if (user >= 0) handle = scePadOpen(user, 0, 0, NULL);
            if (handle < 0) {
                for (int32_t u = 0; u < 8; u++) {
                    if (u == user) continue;
                    handle = scePadOpen(u, 0, 0, NULL);
                    if (handle >= 0) {
                        user = u;
                        slog("[pad] opened with fallback user=%d\n", (int)user);
                        break;
                    }
                }
            }
            if (handle < 0) {
                for (int32_t u = 0; u < 8; u++) {
                    handle = scePadOpen((int32_t)(0x10000000u + (uint32_t)u), 0, 0, NULL);
                    if (handle >= 0) {
                        user = (int32_t)(0x10000000u + (uint32_t)u);
                        slog("[pad] opened user 0x%x\n", (unsigned)user);
                        break;
                    }
                }
            }
            if (handle < 0) {
                if (!logged_no_pad) {
                    logged_no_pad = 1;
                    slog("[pad] open failed for users 0..7 (initial=%d)\n", (int)user);
                }
                pad_sleep_ms(1000);
                continue;
            }
            slog("[pad] opened user=%d handle=%d\n", (int)user, handle);
        }

        pad_sample_t sample;
        memset(&sample, 0, sizeof(sample));
        int n = scePadRead(handle, &sample, 1);
        if (n < 0) {
            slog("[pad] read failed: %d\n", n);
            scePadClose(handle);
            handle = -1;
            pad_sleep_ms(1000);
            continue;
        }
        if (n == 0) {
            pad_sleep_ms(50);
            continue;
        }

        uint32_t buttons = sample.buttons;
        atomic_store(&g_last_buttons, buttons);
        uint32_t ps = buttons & PS_BUTTON_BIT;
        if (have_prev && ps && !(prev & PS_BUTTON_BIT)) {
            uint32_t seq = atomic_fetch_add(&g_ps_seq, 1) + 1;
            int menu = atomic_load(&g_ps_menu_open) ? 0 : 1;
            atomic_store(&g_ps_menu_open, menu);
            slog("[pad] PS button down (seq=%u buttons=%#x connected=%d)\n",
                 seq, buttons, sample.connected);
            logged_ps = 1;
        }
        if (!have_prev && ps && !logged_ps) {
            logged_ps = 1;
            slog("[pad] PS button already down at open (buttons=%#x)\n", buttons);
        }
        prev = buttons;
        have_prev = 1;
        pad_sleep_ms(50);
    }
    if (handle >= 0) scePadClose(handle);
    return NULL;
}

int pad_monitor_start(void) {
    if (atomic_exchange(&g_running, 1)) return 0;
    if (pthread_create(&g_thread, NULL, pad_thread, NULL) != 0) {
        atomic_store(&g_running, 0);
        slog("[pad] thread start failed\n");
        return -1;
    }
    g_thread_started = 1;
    return 0;
}

void pad_monitor_stop(void) {
    atomic_store(&g_running, 0);
    if (g_thread_started) {
        pthread_join(g_thread, NULL);
        g_thread_started = 0;
    }
}

uint32_t pad_monitor_ps_seq(void) {
    return atomic_load(&g_ps_seq);
}

int pad_monitor_ps_menu_open(void) {
    return atomic_load(&g_ps_menu_open);
}

void pad_monitor_menu_clear(void) {
    atomic_store(&g_ps_menu_open, 0);
}

uint32_t pad_monitor_buttons(void) {
    return atomic_load(&g_last_buttons);
}
