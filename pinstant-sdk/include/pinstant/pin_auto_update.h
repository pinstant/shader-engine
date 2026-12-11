/* SPDX-License-Identifier: MIT */
#ifndef PIN_AUTO_UPDATE_H
#define PIN_AUTO_UPDATE_H
/* Shell library policy, no new kernel ABI. Default on; persist in shell prefs. */
void pin_shell_auto_games_set(int enabled);
/* Return1 only for visible work. progress is0..1000 or-1; text is bounded. */
int pin_shell_auto_games_status(char *text,int capacity,int *progress);
/* Call before ANY direct launch/resume, including modal launches. Resume only
 * after control returns to the shell. These functions never yield. */
void pin_shell_auto_games_pause(void);
void pin_shell_auto_games_resume(void);
/* Only an ordinary dashboard frame or a kernel-granted screensaver idle slice
 * may enable work.0 cancels;1 permits. Never call from a game/background app. */
void pin_shell_auto_games_idle(int allowed);
#endif
