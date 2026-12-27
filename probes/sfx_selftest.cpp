/*
 * Host test for the Discord cue player.
 *
 * The real sceAudioOut functions are replaced with counters.  The test checks
 * the exact port contract (main, 256 frames, 48 kHz, S16 stereo), that the
 * left/right volume is set to 0 dB, that the output buffer is 64-byte aligned,
 * that the route state is queried, and that cooldown/disable still work.
 */
#include "stream_sfx.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdarg>
#include <cstdlib>
#include <thread>

static std::atomic<int> init_calls{0};
static std::atomic<int> open_calls{0};
static std::atomic<int> close_calls{0};
static std::atomic<int> output_calls{0};
static std::atomic<int> volume_calls{0};
static std::atomic<int> state_calls{0};
static std::atomic<uintptr_t> last_output_align{0};

static int open_type, open_index, open_len, open_freq, open_format;
static int volume_flag, volume_values[8];
struct fake_port_state {
    uint16_t output;
    uint8_t channel;
    uint8_t reserved;
    int16_t volume;
    uint16_t reroutes;
    uint64_t flags;
    uint64_t unused[2];
};

extern "C" void slog(const char *fmt, ...) {
    (void)fmt;
}

extern "C" int sceAudioOutInit(void) {
    init_calls.fetch_add(1);
    return 0;
}

extern "C" int sceAudioOutOpen(int32_t user, int32_t type, int32_t index,
                               uint32_t len, uint32_t freq, uint32_t param) {
    (void)user;
    open_calls.fetch_add(1);
    open_type = type;
    open_index = index;
    open_len = (int)len;
    open_freq = (int)freq;
    open_format = (int)param;
    return 0x20000000;
}

extern "C" int sceAudioOutSetVolume(int32_t handle, uint32_t flag,
                                    const int32_t *volumes) {
    (void)handle;
    volume_flag = (int)flag;
    for (int i = 0; i < 8; ++i) volume_values[i] = volumes ? volumes[i] : -1;
    volume_calls.fetch_add(1);
    return 0;
}

extern "C" int sceAudioOutGetPortState(int32_t handle, void *state) {
    (void)handle;
    state_calls.fetch_add(1);
    fake_port_state *ps = static_cast<fake_port_state *>(state);
    if (ps) {
        *ps = {};
        ps->output = 0x81;
        ps->channel = 2;
        ps->volume = 127;
        ps->reroutes = 5;
    }
    return 0;
}

extern "C" int sceAudioOutOutput(int32_t handle, const void *buffer) {
    (void)handle;
    output_calls.fetch_add(1);
    last_output_align.store((uintptr_t)buffer & 63u);
    return 0;
}

extern "C" int sceAudioOutClose(int32_t handle) {
    (void)handle;
    close_calls.fetch_add(1);
    return 0;
}

template <typename F>
static bool wait_until(F fn, int timeout_ms) {
    auto deadline = std::chrono::steady_clock::now() +
                    std::chrono::milliseconds(timeout_ms);
    while (std::chrono::steady_clock::now() < deadline) {
        if (fn()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return fn();
}

static int failures;
static void check(bool ok, const char *what) {
    if (!ok) {
        std::fprintf(stderr, "sfx selftest FAILED: %s\n", what);
        failures++;
    }
}

int main(void) {
    stream_sfx_set_enabled(1);
    stream_sfx_play(STREAM_SFX_JOIN);
    check(wait_until([] { return close_calls.load() >= 1; }, 2000),
          "first cue closed");
    check(init_calls.load() == 1, "sceAudioOutInit");
    check(open_calls.load() == 1, "one port open");
    check(open_type == 0 && open_index == 1 && open_len == 256 &&
              open_freq == 48000 && open_format == 1,
          "main1 256-frame 48k S16 stereo");
    check(volume_calls.load() == 1 && volume_flag == 3 &&
              volume_values[0] == 32768 && volume_values[1] == 32768,
          "0 dB stereo volume");
    check(state_calls.load() == 1, "port route state queried");
    check(output_calls.load() > 0, "cue samples output");
    check(last_output_align.load() == 0, "output buffer 64-byte aligned");

    /* A second cue inside the 300 ms cooldown must not reopen the port. */
    stream_sfx_play(STREAM_SFX_JOIN);
    std::this_thread::sleep_for(std::chrono::milliseconds(120));
    check(open_calls.load() == 1 && output_calls.load() > 0,
          "cooldown suppresses immediate replay");

    /* After the cooldown the player is still (re)enabled, but disabling it
     * must stop new work before it reaches AudioOut. */
    std::this_thread::sleep_for(std::chrono::milliseconds(260));
    stream_sfx_set_enabled(0);
    int before_output = output_calls.load();
    int before_open = open_calls.load();
    stream_sfx_play(STREAM_SFX_JOIN);
    std::this_thread::sleep_for(std::chrono::milliseconds(120));
    check(output_calls.load() == before_output && open_calls.load() == before_open,
          "disable suppresses cues");

    if (!failures) std::puts("sfx selftest ok");
    std::fflush(stdout);
    std::fflush(stderr);
    /* The player thread is intentionally detached and remains parked on its
     * condition variable.  Bypass C++ static destruction, which would destroy
     * the mutex/CV while that thread still references them. */
    std::_Exit(failures ? 1 : 0);
}
