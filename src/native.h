/* native.h - the one surface the operating system's own calls come through: the keyboard and mouse input other programs give,
   the screen's lock, elapsed time, and whether the dashboard has a tray on this system. The implementations are the fenced files
   native_win.c, native_linux.c and native_macos.c, one of which CMake builds; nothing else includes a system header. */

#ifndef EA_NATIVE_H
#define EA_NATIVE_H

#include "dashboard.h"

#include <stdbool.h>
#include <stdint.h>

/* Monotonic elapsed milliseconds including time the machine spent asleep. */
uint64_t ea_native_elapsed_ms(void);
/* Starts watching the system's input. False if activity is unavailable at startup; later samples report whether
   activity is known then. */
bool ea_native_input_open(void);
void ea_native_input_close(void);
/* What changed since the last call: whole counts of mouse and keyboard use, and known. */
ea_input_sample ea_native_input_sample(void);
/* Whether the screen is locked, or a screen saver holds it. */
bool ea_native_screen_locked(void);
/* Whether the dashboard puts an icon on the system's tray here. The tray is Windows' only: the other systems have none. */
bool ea_native_tray_supported(void);

#endif
