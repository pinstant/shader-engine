/*
 * pin_input.h - input helpers (libpin): keyboard state, edges, quit request.
 * Key codes are USB HID usages (keyboard page 0x07), the same numbers the
 * kernel reports in pin_event.code. Home (0x4A) is reserved by the OS (it
 * opens the system overlay) and is never delivered to apps.
 *
 * Typical loop:
 *     while (!pin_quit_requested()) {
 *         pin_input_update();                 // drains kernel events once per frame
 *         if (pin_key_pressed(PIN_KEY_SPACE)) jump();
 *         if (pin_key_down(PIN_KEY_LEFT)) x--;
 *         ...draw, present...
 *     }
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 The Pinstant SDK authors
 */
#ifndef PINSTANT_PIN_INPUT_H
#define PINSTANT_PIN_INPUT_H

#include <stdint.h>
#include <pinstant/pin_abi.h>
#include <pinstant/pin.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Raw assigned-player snapshot, player0..7. Set out->size = sizeof *out.
 * Returns PIN_E_NOSYS on older kernels without entry150. */
static inline int pin_input_player(uint32_t player, struct pin_player_state *out)
{
    const struct pin_abi *a = pin_abi();
    return a && PIN_ABI_HAS(a, input_player) && a->input_player
        ? a->input_player(player, out) : PIN_E_NOSYS;
}

/* Canonical helpers use player numbers1..8, NOT raw ABI indices.
 * count counts connected player numbers, not devices or the highest number.
 * Invalid0/9 return false/zero; get returns PIN_E_INVAL. pin_input_update refreshes these
 * once per frame; explicit update reads snapshots without yielding.
 * First observation establishes mouse counter baselines without movement. */
void pin_player_update(void);
int pin_player_count(void);
int pin_player_connected(int player);
int pin_player_get(int player, struct pin_player_state *out);
int pin_player_pad_down(int player, int button);
int pin_player_pad_pressed(int player, int button);
int pin_player_pad_released(int player, int button);
int pin_player_axis(int player, int axis);
int pin_player_key_down(int player, int hid);
int pin_player_key_pressed(int player, int hid);
int pin_player_key_released(int player, int hid);
int pin_player_mouse_down(int player, int button);
int pin_player_mouse_pressed(int player, int button);
int pin_player_mouse_released(int player, int button);
int64_t pin_player_mouse_dx(int player);
int64_t pin_player_mouse_dy(int player);
int64_t pin_player_mouse_wheel(int player);

/* HID keyboard usages */
enum {
    PIN_KEY_A = 0x04, PIN_KEY_B, PIN_KEY_C, PIN_KEY_D, PIN_KEY_E, PIN_KEY_F, PIN_KEY_G,
    PIN_KEY_H, PIN_KEY_I, PIN_KEY_J, PIN_KEY_K, PIN_KEY_L, PIN_KEY_M, PIN_KEY_N,
    PIN_KEY_O, PIN_KEY_P, PIN_KEY_Q, PIN_KEY_R, PIN_KEY_S, PIN_KEY_T, PIN_KEY_U,
    PIN_KEY_V, PIN_KEY_W, PIN_KEY_X, PIN_KEY_Y, PIN_KEY_Z,                 /* 0x1D */
    PIN_KEY_1 = 0x1E, PIN_KEY_2, PIN_KEY_3, PIN_KEY_4, PIN_KEY_5, PIN_KEY_6,
    PIN_KEY_7, PIN_KEY_8, PIN_KEY_9, PIN_KEY_0,                            /* 0x27 */
    PIN_KEY_ENTER = 0x28, PIN_KEY_ESCAPE = 0x29, PIN_KEY_BACKSPACE = 0x2A,
    PIN_KEY_TAB = 0x2B, PIN_KEY_SPACE = 0x2C, PIN_KEY_MINUS = 0x2D,
    PIN_KEY_EQUAL = 0x2E, PIN_KEY_LEFTBRACE = 0x2F, PIN_KEY_RIGHTBRACE = 0x30,
    PIN_KEY_BACKSLASH = 0x31, PIN_KEY_SEMICOLON = 0x33, PIN_KEY_APOSTROPHE = 0x34,
    PIN_KEY_GRAVE = 0x35, PIN_KEY_COMMA = 0x36, PIN_KEY_DOT = 0x37, PIN_KEY_SLASH = 0x38,
    PIN_KEY_CAPSLOCK = 0x39,
    PIN_KEY_F1 = 0x3A, PIN_KEY_F2, PIN_KEY_F3, PIN_KEY_F4, PIN_KEY_F5, PIN_KEY_F6,
    PIN_KEY_F7, PIN_KEY_F8, PIN_KEY_F9, PIN_KEY_F10, PIN_KEY_F11, PIN_KEY_F12, /* 0x45 */
    PIN_KEY_PRINTSCREEN = 0x46, PIN_KEY_SCROLLLOCK = 0x47, PIN_KEY_PAUSE = 0x48,
    PIN_KEY_INSERT = 0x49, PIN_KEY_HOME = 0x4A, PIN_KEY_PAGEUP = 0x4B,
    PIN_KEY_DELETE = 0x4C, PIN_KEY_END = 0x4D, PIN_KEY_PAGEDOWN = 0x4E,
    PIN_KEY_RIGHT = 0x4F, PIN_KEY_LEFT = 0x50, PIN_KEY_DOWN = 0x51, PIN_KEY_UP = 0x52,
    PIN_KEY_KP_ENTER = 0x58,
    PIN_KEY_LEFTCTRL = 0xE0, PIN_KEY_LEFTSHIFT = 0xE1, PIN_KEY_LEFTALT = 0xE2,
    PIN_KEY_LEFTGUI = 0xE3, PIN_KEY_RIGHTCTRL = 0xE4, PIN_KEY_RIGHTSHIFT = 0xE5,
    PIN_KEY_RIGHTALT = 0xE6, PIN_KEY_RIGHTGUI = 0xE7,
};

/* Drain all pending kernel events: updates key state and edges, records
 * quit/card-removed requests, calls pin_yield(). Call once per frame. */
void pin_input_update(void);

int  pin_key_down(int hid);         /* held now */
int  pin_key_pressed(int hid);      /* went down since the previous pin_input_update() */
int  pin_key_released(int hid);     /* went up since the previous pin_input_update() */
int  pin_quit_requested(void);      /* Quit chosen in the overlay / card removed: save and return from pin_main */
int  pin_paused(void);              /* between PIN_EV_PAUSED and PIN_EV_RESUMED (overlay open) */

/* Raw events instead of (or as well as) the state above. Returns 1 and fills
 * *ev for each queued event, 0 when none are left. Events read here are
 * also applied to the state (pin_key_down etc.). Don't mix with
 * pin_input_update() in the same frame unless you want edges per call. */
int  pin_input_poll(struct pin_event *ev);

/* ---- gamepads (PIN_PAD_* in pin_abi.h; legacy slots 0..7 = Players1..8, PIN_PAD_SLOTS) ----
 * Kept up to date by pin_input_update()/pin_input_poll() from the
 * PIN_EV_PAD_* events. The Guide button is never delivered. */
int  pin_pad_connected(int slot);            /* assigned pads connected to this logical player slot */
int  pin_pad_down(int slot, int button);     /* PIN_PAD_* held now */
int  pin_pad_pressed(int slot, int button);  /* went down since the previous pin_input_update() */
int  pin_pad_released(int slot, int button);
int  pin_pad_axis(int slot, int axis);       /* PIN_PAD_AXIS_*: -32768..32767 (triggers 0..32767), raw */
/* Kernel snapshot (input_pad); PIN_E_NOSYS on kernels without it. */
int  pin_pad_get(int slot, struct pin_pad_state *out);
/* Keyboard or pad used last (PIN_INPUT_KEYBOARD / PIN_INPUT_PAD; then
 * *pad_kind = PIN_PAD_KIND_*, may be NULL), for button hints. rc7;
 * PIN_E_NOSYS on older kernels (track it yourself there). */
int  pin_input_last_device(int *pad_kind);

/* Translate a key to ASCII (US layout) using shift; 0 if none. */
int  pin_key_to_ascii(int hid, int shift);

/* Optional callback for every event pin_input_update() drains. */
extern void (*pin_input_event_hook)(const struct pin_event *ev);

#ifdef __cplusplus
}
#endif
#endif
