#ifndef STREAM_GW_H
#define STREAM_GW_H

#include <stddef.h>
#include <stdint.h>

typedef enum {
    STREAM_STATE_IDLE = 0,
    STREAM_STATE_CONNECTING,
    STREAM_STATE_LIVE,
    STREAM_STATE_STOPPING,
    STREAM_STATE_ERROR,
} stream_state_t;

typedef struct stream_status {
    int gw_connected;
    char username[64];
    char user_id[32];
    char guild_id[32];
    char channel_id[32];
    int in_voice;
    char game_title_id[16];
    char game_title[128];

    stream_state_t state;
    int paused;
    char last_error[128];

    uint32_t width;
    uint32_t height;
    uint32_t fps;
    uint32_t bitrate;
    uint16_t dave_version;
    uint32_t viewer_count;

    uint64_t video_frames;
    uint64_t video_keyframes;
    uint64_t video_bytes;
    uint64_t audio_packets;
    uint64_t audio_bytes;
    uint32_t live_video_kbps;
    uint32_t live_fps;
    int vc_bridge_ready;
} stream_status_t;

/* Start the main Discord Gateway background thread (loads token from vault.bin). */
int stream_gw_start(void);

/* Stop everything cleanly. */
void stream_gw_stop_all(void);

/* Request Go Live stream start with chosen preset. Returns 0 if accepted. */
int stream_gw_request_start(uint32_t width, uint32_t height, uint32_t fps, uint32_t bitrate);

/* Request Go Live stream stop. */
void stream_gw_request_stop(void);

/* Stream the Home screen (whole-screen capture while no game runs). Takes
 * effect immediately, also while live. */
void stream_gw_set_home_stream(int on);
int stream_gw_get_home_stream(void);

/* Include Discord voice chat audio in PS5 Share video clips by clearing
 * SCE_AUDIO_OUT_PARAM_ATTR_RESTRICTED on libdiscord's VOICE port. Takes
 * effect on the next voice channel join. */
void stream_gw_set_voice_clips(int on);
int stream_gw_get_voice_clips(void);

/* App id that has controller focus (SceShellUI while the Control Center is open). */
void stream_gw_set_controller_focus(uint32_t app_id);

/* The PS5 user logged out (rest mode, user switch) or back in. While logged
 * out, presence shows no game. */
void stream_gw_set_user_logged_in(int logged_in);

/* Snapshot current status for HTTP UI. */
void stream_gw_get_status(stream_status_t *out);

/* Register/clear the SceDiscordDaemon (libdiscord.sprx) bridge cave for
 * simultaneous PS5 Game Base voice + Go Live streaming.
 */
void stream_gw_set_daemon_bridge(int dd_pid, uint64_t dd_cave);

/* Shared ShellUI token-gating state (see caves/shellui_cave.c). */
void stream_gw_set_shellui(int shell_pid, uintptr_t cave);

/* Cached guild/category/voice channel list (sorted in Discord category+position order).
 * Allocates a NUL-terminated buffer into *out (caller frees with free()) and returns
 * its byte length (excluding NUL), or -1 on error. */
int stream_gw_get_channels_json_alloc(char **out);
/* Refresh guild voice channels and DM/group-DM call targets from Discord's
 * REST API (used by the web panel when its own gateway is disconnected). */
int stream_gw_refresh_channels(void);

/* Queue a native PS5 Discord voice channel join/leave (polled by ShellUI Hermes hook). */
uint32_t stream_gw_request_vc_join(const char *guild_id, const char *channel_id);
uint32_t stream_gw_request_vc_leave(void);
int stream_gw_get_vc_cmd_json(char *out, size_t cap);
void stream_gw_ack_vc_cmd(uint32_t seq, int ok, const char *err);

/* ---- Watching other users' Go Live streams (web viewer) ---- */

typedef struct stream_watch_creds {
    int state; /* 0 none, 1 waiting for Discord, 2 ready, 3 ended, 4 error */
    char key[160];
    char streamer_id[32];
    char self_user_id[32];
    char session_id[64];
    char rtc_server_id[32];
    char rtc_channel_id[32];
    char endpoint[160];
    char token[160];
    char error[160];
} stream_watch_creds_t;

/* Ask Discord to watch stream_key (OP 20). Returns 0 if the request was
 * queued, -2 while an old watch is being cancelled (retry), or -1 if watching
 * is not possible (for example, the console is not in a voice channel).  The
 * voice reply is exposed by stream_gw_watch_get(). */
int stream_gw_watch_begin(const char *stream_key);

/* Stop watching and send OP 19 for the watched stream. */
void stream_gw_watch_cancel(void);

/* Snapshot the current watch request. */
int stream_gw_watch_get(stream_watch_creds_t *out);

/* Ask the main Gateway for an existing private-call state (OP 13 Call
 * Connect).  The reply (CALL_CREATE) populates the call's voice states and
 * live streams. */
int stream_gw_request_call_sync(const char *channel_id);

/* Controller-focus snapshot used by the overlay to get out of full-screen
 * mode when the system UI (Control Center/Game Base) takes focus. */
uint32_t stream_gw_controller_focus_seq(void);
uint32_t stream_gw_controller_focus_app(void);
uint32_t stream_gw_game_app_id(void);

/* Cached result of sceSystemServiceGetStatus: -1 unknown/unavailable,
 * 0 = system UI is not overlaid, 1 = Control Center/quick menu is overlaid.
 * stream_gw_system_ui_seen() stays 1 once the overlay has been observed, so
 * the UI can refuse to enter a native Full Screen it cannot guarantee exiting. */
int stream_gw_system_ui_state(void);
int stream_gw_system_ui_seen(void);

/* Active streams discovered from voice-state self_stream flags (JSON object).
 * Allocates a NUL-terminated buffer into *out (caller frees with free()) and
 * returns its byte length, or -1 on error. */
int stream_gw_get_streams_json_alloc(char **out);

/* Copy the live stream that belongs to the current call/channel.
 * Returns 1 when found, 0 otherwise. */
int stream_gw_get_current_stream(char *key, size_t keycap,
                                 char *name, size_t namecap);

/* Set when Discord rejects the saved token with close code 4004.  The watcher
 * consumes it and switches back to the QR sign-in page without needing a
 * restart or a persistent reauth flag. */
int stream_gw_take_reauth(void);

/* Display name for a stream key (0 on success). */
int stream_gw_get_stream_name(const char *stream_key, char *out, size_t cap);

/* JSON array of streamer names currently live in the user's voice channel
 * (used by the on-console voice overlay). Caller frees with free(). */
int stream_gw_get_live_names_json_alloc(char **out);

/* Recent voice-channel / DM messages for the in-game overlay (JSON array). */
int stream_gw_get_chat_toasts_json(char *out, size_t cap);

#endif
