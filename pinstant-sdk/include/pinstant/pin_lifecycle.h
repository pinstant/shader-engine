/*
 * pin_lifecycle.h - libpin: the app asks to quit or to be suspended.
 *
 * Games and full-screen apps can ask the console for what the player could
 * choose in the mini-dash (Home), e.g. from an in-game "Save & quit" or
 * "Save & return to dashboard" menu item:
 *
 *     pin_request_quit()     -> QUIT_REQUEST arrives: save, return from pin_main
 *     pin_request_suspend()  -> SUSPENDING arrives: save; the console freezes
 *                               the game, writes it to the card and shows the
 *                               dashboard; it continues when the player resumes
 *                               it (also after a reboot)
 *
 * The answer comes as the same events the mini-dash sends, so ONE save path
 * handles both (pin_save_requested() is 1 on the frame either arrives):
 *
 *     while (!pin_quit_requested()) {
 *         pin_input_update();
 *         if (pin_save_requested()) save_game();   // Quit or Suspend, ours or the player's
 *         if (menu_item_chosen == SAVE_AND_RETURN)
 *             if (pin_request_suspend() < 0) pin_request_quit();   // can't suspend: quit instead
 *         ...
 *     }
 *     return 0;
 *
 * Both return 0 when accepted, else a PIN_E_* code; the console may refuse
 * (see pin_abi.h "App lifecycle requests"): PIN_E_NOTSUP (modal apps,
 * microapps, screensavers can't suspend; shells can't do either),
 * PIN_E_ACCES (suspend: the game opted out with "suspend": "none"),
 * PIN_E_NOSPC (no card / no room), PIN_E_BUSY (a quit or suspend is already
 * under way, or the mini-dash is open), PIN_E_AGAIN (suspend: it must follow
 * a key or button press from the last 30 s).
 * On a kernel without the calls (before ABI rc9) pin_request_quit() still
 * works: libpin raises pin_quit_requested() itself; pin_request_suspend()
 * returns PIN_E_NOSYS.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 The Pinstant SDK authors
 */
#ifndef PINSTANT_PIN_LIFECYCLE_H
#define PINSTANT_PIN_LIFECYCLE_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

int pin_request_quit(void);
int pin_request_suspend(void);
/* Would it be accepted now? 0 = yes, else the PIN_E_* it would return (for
 * greying out a menu item; nothing happens). */
int pin_can_request_quit(void);
int pin_can_request_suspend(void);

/* The app watcher closes a program that makes no progress (no present,
 * vsync, event poll, yield or sleep) for 5 s, after asking the player.
 * Long work without frames (loading a level) should say so first: up to ms
 * (capped at 30000) is fine; call again for more, pin_loading(0) when done.
 * Returns the ms granted (PIN_E_NOSYS on kernels before ABI rc9). */
int pin_loading(uint32_t ms);

/* 1 on the frame (pin_input_update) a QUIT_REQUEST or SUSPENDING arrived:
 * write your save now. */
int pin_save_requested(void);
/* 1 between PIN_EV_SUSPENDING and the next PIN_EV_RESUMED. */
int pin_suspending(void);

#ifdef __cplusplus
}
#endif

#endif
