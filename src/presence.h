/* Active PS5/PS4 game detector for Discord Rich Presence ("Playing <Game>").
 * Zero firmware-specific offsets: uses KERN_PROC_PROC + sceKernelGetAppInfo + param.json/param.sfo.
 */
#ifndef PRESENCE_H
#define PRESENCE_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Returns 1 if a PS5/PS4 game is running (fills tid_out, name_out and its app id), 0 if not. */
int presence_detect_game(char *tid_out, size_t tid_cap, char *name_out, size_t name_cap,
                         uint32_t *app_id_out);

/* App id of the app that has focus (a game in the foreground has its own app id;
 * the Home screen reports SceShellUI's), or 0 if it can't be read. */
uint32_t presence_focused_app_id(void);

/* 1 when the PS5 system UI (Control Center / quick menu) is overlaid on top
 * of the running application, 0 when it is not, -1 when the status query is
 * unavailable. Used by the native stream overlay so Full Screen can get out of
 * the way of the system menu. */
int presence_system_ui_overlaid(void);

#ifdef __cplusplus
}
#endif

#endif
