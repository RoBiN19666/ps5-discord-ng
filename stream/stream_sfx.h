#ifndef STREAM_SFX_H
#define STREAM_SFX_H

#ifdef __cplusplus
extern "C" {
#endif

enum stream_sfx_cue {
    STREAM_SFX_JOIN = 0,
    STREAM_SFX_LEAVE,
    STREAM_SFX_STREAM_START,
    STREAM_SFX_STREAM_END,
    STREAM_SFX_COUNT
};

/* Queue one short Discord-style interface sound.  Thread-safe and non-blocking. */
void stream_sfx_play(int cue);
void stream_sfx_set_enabled(int on);
int stream_sfx_enabled(void);

#ifdef __cplusplus
}
#endif

#endif
