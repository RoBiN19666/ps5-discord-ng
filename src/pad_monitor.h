#ifndef PAD_MONITOR_H
#define PAD_MONITOR_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Start a low-rate DualSense monitor.  It only reads the pad; it never
 * consumes or injects input.  Used to notice the system PS button so the
 * full-screen ShellUI overlay can get out of the way of the Control Center. */
int pad_monitor_start(void);
void pad_monitor_stop(void);

/* Increments on every physical PS-button press edge. */
uint32_t pad_monitor_ps_seq(void);

/* Best-effort guess: the PS/menu surface was opened by the last PS press and
 * has not been closed by another PS press yet. */
int pad_monitor_ps_menu_open(void);
void pad_monitor_menu_clear(void);
int pad_monitor_restart_control_center(void);
int pad_monitor_launch_voice_overlay(void);
int pad_monitor_launch_uri(const char *uri);

/* Last raw button word seen, for diagnostics. */
uint32_t pad_monitor_buttons(void);

#ifdef __cplusplus
}
#endif

#endif
