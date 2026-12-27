#include "pad_monitor.h"
#include "stream_log.h"

#include <pthread.h>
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

static void *pad_thread(void *arg) {
    (void)arg;
    int32_t user = -1;
    int handle = -1;
    int logged_ps = 0, logged_no_pad = 0;
    int have_prev = 0;
    uint32_t prev = 0;

    scePadInit();
    sceUserServiceInitialize(NULL);
    if (sceUserServiceGetInitialUser(&user) != 0) user = 0;

    while (atomic_load(&g_running)) {
        if (handle < 0) {
            handle = scePadOpen(user, 0, 0, NULL);
            if (handle < 0) {
                if (!logged_no_pad) {
                    logged_no_pad = 1;
                    slog("[pad] open failed (user=%d)\n", (int)user);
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
