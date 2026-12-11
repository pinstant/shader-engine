// pui_input.c - libpinui: pin_events -> navigation bits and typed text.
// Never logs or stores what is typed beyond this frame's text[].
// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The Pinstant SDK authors
#include <string.h>
#include <pinstant/pin_abi.h>
#include "pui_int.h"

#define STICK_ON  16000              // past this the stick counts as a press
#define STICK_OFF 9000               // back under this: centred again

void pui_input_reset(struct pui_input *in) { memset(in, 0, sizeof *in); }

void pui_input_frame(struct pui_input *in)
{
    in->nav = 0;
    in->text[0] = 0;
    in->ntext = 0;
    in->quit = 0;
    in->changed = 0;
}

int pui_hid_char(int hid, int shift)
{
    static const char num[] = "1234567890", numS[] = "!@#$%^&*()";
    static const char sym[] = "-=[]\\#;'`,./", symS[] = "_+{}|~:\"~<>?";
    if (hid >= 0x04 && hid <= 0x1D) return (shift ? 'A' : 'a') + hid - 0x04;
    if (hid >= 0x1E && hid <= 0x27) return (shift ? numS : num)[hid - 0x1E];
    if (hid == 0x2C) return ' ';
    if (hid >= 0x2D && hid <= 0x38) return (shift ? symS : sym)[hid - 0x2D];
    switch (hid) {                   // keypad
    case 0x54: return '/';
    case 0x55: return '*';
    case 0x56: return '-';
    case 0x57: return '+';
    case 0x62: return '0';
    case 0x63: return '.';
    default: break;
    }
    if (hid >= 0x59 && hid <= 0x61) return '1' + hid - 0x59;
    return 0;
}

static void typed(struct pui_input *in, int ch)
{
    if (in->ntext < (int)sizeof in->text - 1) { in->text[in->ntext++] = (char)ch; in->text[in->ntext] = 0; }
}

static int stick_bit(int x, int y, int prev)
{
    int ax = x < 0 ? -x : x, ay = y < 0 ? -y : y;
    int m = ax > ay ? ax : ay;
    if (m < (prev ? STICK_OFF : STICK_ON)) return 0;
    if (ax > ay) return x < 0 ? PUI_NAV_LEFT : PUI_NAV_RIGHT;
    return y < 0 ? PUI_NAV_UP : PUI_NAV_DOWN;
}

void pui_input_event(struct pui_input *in, const struct pin_event *ev)
{
    in->changed = 1;
    switch (ev->type) {
    case PIN_EV_KEY_DOWN: {
        int shift = (ev->mods & PIN_MOD_SHIFT) != 0;
        switch (ev->code) {
        case 0x52: in->nav |= PUI_NAV_UP; return;
        case 0x51: in->nav |= PUI_NAV_DOWN; return;
        case 0x50: in->nav |= PUI_NAV_LEFT; return;
        case 0x4F: in->nav |= PUI_NAV_RIGHT; return;
        case 0x28: case 0x58: in->nav |= PUI_NAV_OK; return;
        case 0x29: in->nav |= PUI_NAV_BACK; return;
        case 0x2A: case 0x4C: in->nav |= PUI_NAV_ERASE; return;
        case 0x2B: in->nav |= shift ? PUI_NAV_PREV : PUI_NAV_NEXT; return;
        default: break;
        }
        if (ev->mods & (PIN_MOD_CTRL | PIN_MOD_ALT | PIN_MOD_GUI)) return;
        int ch = pui_hid_char(ev->code, shift);
        if (ch) typed(in, ch);
        return;
    }
    case PIN_EV_PAD_BUTTON:
        if (!ev->value) return;
        switch (ev->code) {
        case PIN_PAD_UP: in->nav |= PUI_NAV_UP; break;
        case PIN_PAD_DOWN: in->nav |= PUI_NAV_DOWN; break;
        case PIN_PAD_LEFT: in->nav |= PUI_NAV_LEFT; break;
        case PIN_PAD_RIGHT: in->nav |= PUI_NAV_RIGHT; break;
        case PIN_PAD_A: in->nav |= PUI_NAV_OK; break;
        case PIN_PAD_B: in->nav |= PUI_NAV_BACK; break;
        case PIN_PAD_X: in->nav |= PUI_NAV_ERASE; break;
        case PIN_PAD_Y: in->nav |= PUI_NAV_ALT; break;
        case PIN_PAD_START: in->nav |= PUI_NAV_MENU; break;
        case PIN_PAD_LB: in->nav |= PUI_NAV_PREV; break;
        case PIN_PAD_RB: in->nav |= PUI_NAV_NEXT; break;
        default: break;
        }
        return;
    case PIN_EV_PAD_AXIS: {
        if (ev->code == PIN_PAD_AXIS_LX) in->sx = ev->value;
        else if (ev->code == PIN_PAD_AXIS_LY) in->sy = ev->value;
        else return;
        int b = stick_bit(in->sx, in->sy, in->stick_dir);
        if (b && b != in->stick_dir) in->nav |= (uint32_t)b;
        in->stick_dir = b;
        return;
    }
    case PIN_EV_QUIT_REQUEST:
    case PIN_EV_CARD_REMOVED:
        in->quit = 1;
        return;
    case PIN_EV_PAUSED: in->paused = 1; return;
    case PIN_EV_RESUMED: in->paused = 0; return;
    default:
        return;
    }
}
