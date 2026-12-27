#include "stream_sfx.h"
#include "stream_log.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <deque>
#include <mutex>
#include <pthread.h>
#include <unistd.h>

extern "C" {
int sceAudioOutInit(void);
int sceAudioOutOpen(int32_t user, int32_t type, int32_t index, uint32_t len,
                    uint32_t freq, uint32_t param);
int sceAudioOutSetVolume(int32_t handle, uint32_t flag, const int32_t *volumes);
int sceAudioOutGetPortState(int32_t handle, void *state);
int sceAudioOutOutput(int32_t handle, const void *buffer);
int sceAudioOutClose(int32_t handle);

extern const int16_t dng_sfx_user_join[];
extern const int16_t dng_sfx_user_join_end[];
extern const int16_t dng_sfx_user_leave[];
extern const int16_t dng_sfx_user_leave_end[];
extern const int16_t dng_sfx_stream_started[];
extern const int16_t dng_sfx_stream_started_end[];
extern const int16_t dng_sfx_stream_ended[];
extern const int16_t dng_sfx_stream_ended_end[];
}

namespace {

struct asset {
    const int16_t *begin;
    const int16_t *end;
};

const asset kAssets[STREAM_SFX_COUNT] = {
    { dng_sfx_user_join, dng_sfx_user_join_end },
    { dng_sfx_user_leave, dng_sfx_user_leave_end },
    { dng_sfx_stream_started, dng_sfx_stream_started_end },
    { dng_sfx_stream_ended, dng_sfx_stream_ended_end },
};

std::mutex g_mtx;
std::condition_variable g_cv;
std::deque<int> g_queue;
std::atomic<int> g_enabled{1};
bool g_started = false;

uint64_t now_ms() {
    using namespace std::chrono;
    return (uint64_t)duration_cast<milliseconds>(
        steady_clock::now().time_since_epoch()).count();
}

void *sfx_thread(void *) {
    uint64_t last_play[STREAM_SFX_COUNT] = {0, 0, 0, 0};
    static const uint64_t kCooldownMs[STREAM_SFX_COUNT] = {300, 300, 300, 1500};
    int port = -1;
    bool init_tried = false;
    bool open_logged = false;
    auto close_if_empty = [&]() {
        bool empty;
        {
            std::lock_guard<std::mutex> lock(g_mtx);
            empty = g_queue.empty();
        }
        if (empty && port >= 0) {
            sceAudioOutClose(port);
            port = -1;
        }
    };
    for (;;) {
        int cue = -1;
        {
            std::unique_lock<std::mutex> lock(g_mtx);
            g_cv.wait(lock, [] { return !g_queue.empty(); });
            cue = g_queue.front();
            g_queue.pop_front();
        }
        if (cue < 0 || cue >= STREAM_SFX_COUNT) continue;
        if (!g_enabled.load()) { close_if_empty(); continue; }
        const asset &a = kAssets[cue];
        size_t total = (size_t)(a.end - a.begin);
        if (!a.begin || !a.end || total == 0) continue;
        if (last_play[cue] && now_ms() - last_play[cue] < kCooldownMs[cue]) {
            close_if_empty();
            continue;
        }
        last_play[cue] = now_ms();

        if (!init_tried) {
            init_tried = true;
            int irc = sceAudioOutInit();
            if (irc < 0) slog("[sfx] sceAudioOutInit=%#x\n", irc);
        }
        if (port < 0) {
            /* A second main port, then a BGM port.  The native watch audio
             * uses main port 0, so these stay independent on every firmware
             * that allows more than one port per process. */
            port = sceAudioOutOpen(0xff, 0, 1, 256, 48000, 1);
            if (port < 0) port = sceAudioOutOpen(0xff, 1, 0, 256, 48000, 1);
            if (port < 0) {
                if (!open_logged) {
                    open_logged = true;
                    slog("[sfx] could not open an audio port (main1 then bgm0)\n");
                }
                continue;
            }
            int32_t volumes[8] = {32768, 32768, 32768, 32768,
                                  32768, 32768, 32768, 32768};
            int vrc = sceAudioOutSetVolume(port, 0x3, volumes);
            if (vrc < 0 && !open_logged)
                slog("[sfx] interface volume set failed: %#x\n", vrc);
            struct port_state {
                uint16_t output;
                uint8_t channel;
                uint8_t reserved;
                int16_t volume;
                uint16_t reroutes;
                uint64_t flags;
                uint64_t unused[2];
            } ps = {};
            if (sceAudioOutGetPortState(port, &ps) == 0 && !open_logged)
                slog("[sfx] interface route output=%#x channel=%u volume=%d reroutes=%u\n",
                     (unsigned)ps.output, (unsigned)ps.channel,
                     (int)ps.volume, (unsigned)ps.reroutes);
            if (!open_logged) slog("[sfx] interface audio port %d ready\n", port);
            open_logged = true;
        }

        alignas(64) int16_t block[512];
        size_t off = 0;
        uint64_t out_start = now_ms();
        bool output_ok = true;
        while (off < total) {
            size_t take = total - off;
            if (take > 512) take = 512;
            for (size_t i = 0; i < take; ++i)
                block[i] = (int16_t)((int)a.begin[off + i] * 80 / 100);
            for (size_t i = take; i < 512; ++i) block[i] = 0;
            int rc = sceAudioOutOutput(port, block);
            if (rc < 0) {
                slog("[sfx] audio output %#x\n", rc);
                output_ok = false;
                break;
            }
            off += take;
        }
        if (output_ok) {
            /* AudioOut can queue a few grains before it blocks.  Keep the port
             * alive for the full cue even if the driver returned early, so the
             * final queued blocks are not cut off by the close below. */
            uint64_t expected_ms = (uint64_t)(total / 2) * 1000 / 48000;
            uint64_t elapsed = now_ms() - out_start;
            if (elapsed + 30 < expected_ms)
                usleep((useconds_t)((expected_ms - elapsed) * 1000));
        }

        close_if_empty();
    }
    return nullptr;
}

} // namespace

extern "C" void stream_sfx_play(int cue) {
    if (cue < 0 || cue >= STREAM_SFX_COUNT) return;
    if (!g_enabled.load()) return;
    bool start = false;
    {
        std::lock_guard<std::mutex> lock(g_mtx);
        if (!g_started) {
            pthread_t th;
            if (pthread_create(&th, nullptr, sfx_thread, nullptr) != 0) {
                slog("[sfx] could not start audio thread\n");
                return;
            }
            pthread_detach(th);
            g_started = true;
            start = true;
        }
        g_queue.push_back(cue);
    }
    (void)start;
    g_cv.notify_one();
}

extern "C" void stream_sfx_set_enabled(int on) {
    g_enabled.store(on ? 1 : 0);
}

extern "C" int stream_sfx_enabled(void) {
    return g_enabled.load();
}
