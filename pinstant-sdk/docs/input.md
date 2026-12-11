# Input

Keyboard input and lifecycle events come from the kernel as `struct pin_event`
records. libpin turns them into simple key state with edges. Header:
[`<pinstant/pin_input.h>`](../include/pinstant/pin_input.h) (included by
`<pinstant/pin.h>`).

Games receive assigned player input. Multiple controllers assigned to the same
player combine their buttons; axes use the strongest absolute value. Keyboard
and mouse devices combine within their assigned player too.

## The frame loop

```c
while (!pin_quit_requested()) {
    pin_input_update();                     /* once per frame */
    if (pin_key_pressed(PIN_KEY_SPACE)) jump();
    if (pin_key_down(PIN_KEY_LEFT)) x--;
    /* ... update, draw, present ... */
}
/* save, then return from pin_main */
```

## API

| Function | Meaning |
|---|---|
| `void pin_input_update(void)` | Call once per frame. Clears last frame's edges, calls `pin_yield()`, then drains every queued event: updates key state and edges, records quit and pause state, and calls `pin_input_event_hook` for each event. |
| `int pin_key_down(int hid)` | The key is held now. |
| `int pin_key_pressed(int hid)` | The key went down since the previous `pin_input_update()`. |
| `int pin_key_released(int hid)` | The key went up since the previous `pin_input_update()`. |
| `int pin_quit_requested(void)` | `PIN_EV_QUIT_REQUEST` or `PIN_EV_CARD_REMOVED` arrived. Save and return from `pin_main`. |
| `int pin_paused(void)` | Between `PIN_EV_PAUSED` and `PIN_EV_RESUMED` (the system overlay is open). |
| `int pin_input_poll(struct pin_event *ev)` | Raw events: returns 1 and fills `*ev`, or 0 when none are left. Events read here also update the key state. It does not call the hook or `pin_yield()`. |
| `int pin_key_to_ascii(int hid, int shift)` | ASCII for a key (US layout), using `shift`; 0 if none. Letters, digits, punctuation, Enter (`\n`), Escape, Backspace, Tab, Space. |
| `void (*pin_input_event_hook)(const struct pin_event *ev)` | Optional callback for every event `pin_input_update()` drains. |
| `int pin_pad_connected(int slot)` | An assigned player has at least one pad; slot 0..7 means Player 1..8. |
| `int pin_pad_down(int slot, int b)` / `pin_pad_pressed` / `pin_pad_released` | Pad button `PIN_PAD_*`, like the key functions. |
| `int pin_pad_axis(int slot, int axis)` | `PIN_PAD_AXIS_*`: sticks -32768..32767 (+Y = down), triggers 0..32767. Raw: apply your own deadzone. |
| `int pin_pad_get(int slot, struct pin_pad_state *out)` | Kernel snapshot (`input_pad`); `PIN_E_NOSYS` on older kernels. |

Use either `pin_input_update()` or a `pin_input_poll()` loop each frame. If you
mix them in one frame you get edges per call.

When `PIN_EV_PAUSED` arrives, libpin releases all held keys (the overlay had
the keyboard). Edges are bit flags per frame, so a key pressed and released
within one frame shows as both pressed and released.

## Key codes

Key codes are USB HID usages from the keyboard page (0x07), the same numbers
the kernel reports in `pin_event.code`. Constants are `PIN_KEY_*`:

| Range | Keys |
|---|---|
| 0x04..0x1D | `PIN_KEY_A` .. `PIN_KEY_Z` |
| 0x1E..0x27 | `PIN_KEY_1` .. `PIN_KEY_9`, `PIN_KEY_0` |
| 0x28..0x38 | `ENTER`, `ESCAPE`, `BACKSPACE`, `TAB`, `SPACE`, `MINUS`, `EQUAL`, `LEFTBRACE`, `RIGHTBRACE`, `BACKSLASH`, `SEMICOLON` (0x33), `APOSTROPHE`, `GRAVE`, `COMMA`, `DOT`, `SLASH` |
| 0x39 | `CAPSLOCK` |
| 0x3A..0x45 | `PIN_KEY_F1` .. `PIN_KEY_F12` |
| 0x46..0x52 | `PRINTSCREEN`, `SCROLLLOCK`, `PAUSE`, `INSERT`, `HOME` (reserved, see below), `PAGEUP`, `DELETE`, `END`, `PAGEDOWN`, `RIGHT`, `LEFT`, `DOWN`, `UP` |
| 0x58 | `KP_ENTER` |
| 0xE0..0xE7 | `LEFTCTRL`, `LEFTSHIFT`, `LEFTALT`, `LEFTGUI`, `RIGHTCTRL`, `RIGHTSHIFT`, `RIGHTALT`, `RIGHTGUI` |

Any HID usage below 256 works with the state functions, even without a named
constant.

**Home (0x4A) is reserved by the OS.** It opens the system overlay and is
never delivered to apps. Do not bind anything to it.

## Gamepads

Up to eight assigned players are available. Legacy `pin_pad_*` slots are
zero-based: slot 0 means Player 1, regardless of physical USB/Bluetooth slot.
Xbox 360,
Xbox One / Series, DualShock 4, DualSense, Switch Pro and HID gamepads all map
to one layout:

| Code | Button | Code | Button |
|---|---|---|---|
| `PIN_PAD_A` 0 | bottom (Cross) | `PIN_PAD_UP` 10 | d-pad |
| `PIN_PAD_B` 1 | right (Circle) | `PIN_PAD_DOWN` 11 | |
| `PIN_PAD_X` 2 | left (Square) | `PIN_PAD_LEFT` 12 | |
| `PIN_PAD_Y` 3 | top (Triangle) | `PIN_PAD_RIGHT` 13 | |
| `PIN_PAD_LB` 4, `RB` 5 | shoulders | `PIN_PAD_LT` 14, `RT` 15 | trigger past 50% (also axes) |
| `PIN_PAD_BACK` 6 | View / Share / Select / Minus | `PIN_PAD_MISC` 16 | Share (Series), touchpad, Capture |
| `PIN_PAD_START` 7 | Menu / Options / Start / Plus | `PIN_PAD_GUIDE` 17 | never delivered |
| `PIN_PAD_LS` 8, `RS` 9 | stick clicks | | |

Axes: `PIN_PAD_AXIS_LX`, `LY`, `RX`, `RY`, `LT`, `RT` (0..5). Kinds:
`PIN_PAD_KIND_GENERIC`, `XBOX360`, `XBOXONE`, `PS4`, `PS5`, `SWITCH` (1..6).

**Guide / PS / Home is reserved by the OS**, like keyboard Home: it opens the
system overlay. Shells should map pads the way the kernel's own UI does:
d-pad or left stick = arrows, A = Enter, B = Esc, Start = Enter, Back = Tab.

```c
pin_input_update();
for (int s = 0; s < PIN_PAD_SLOTS; s++) {
    if (!pin_pad_connected(s)) continue;
    int x = pin_pad_axis(s, PIN_PAD_AXIS_LX);
    if (x > -8000 && x < 8000) x = 0;           /* deadzone */
    if (pin_pad_pressed(s, PIN_PAD_A)) jump(s);
}
```

## Assigned player API

Call `pin_input_update()` once per frame, then use `pin_player_*` with player
numbers **1 through 8**. `pin_player_connected(player)` includes any connected,
enabled assigned pad, keyboard or mouse. `pin_player_count()` counts unique
connected player numbers: Players 1, 2 and 4 give 3, even if several devices
belong to Player 2. Iterate all eight player numbers; the count is not a highest
player number.

```c
pin_input_update();
for (int player = 1; player <= PIN_INPUT_PLAYERS; ++player) {
    if (!pin_player_connected(player)) continue;
    if (pin_player_pad_pressed(player, PIN_PAD_A) ||
        pin_player_key_pressed(player, PIN_KEY_SPACE)) jump(player);
    int x = pin_player_axis(player, PIN_PAD_AXIS_LX);
    /* pin_player_mouse_dx/dy/wheel and mouse_down/pressed/released */
    move_player(player, x);
}
```

The button, key and mouse helpers expose held/pressed/released state.
`pin_player_get(player, &state)` copies the combined snapshot; invalid player
numbers return `PIN_E_INVAL`. Other helpers return zero for invalid numbers,
including 0 and 9. Newly connected mice establish a movement baseline.

### Numbering and compatibility

- High-level `pin_player_*` helpers take **1..8**. Code using the earlier
  zero-based experimental helpers must add 1 to its argument when rebuilt.
- The raw ABI `pin_input_player(index, &state)` stays **0..7**. Its 112-byte
  snapshot and ABI table layout are unchanged.
- Legacy `pin_pad_*` helpers remain **0..7**, mapped to assigned Players 1..8.
  Old statically compiled four-slot games keep their first four slots and
  receive the combined assigned events without recompilation on the updated
  kernel. `pin_key_*` and legacy mouse helpers receive assigned Player 1 only.
  Dashboard/system device management retains physical identities and all-device
  navigation.
- `PIN_PAD_SLOTS` is now 8 for new builds; it does not size a public ABI struct.
  Connection, kind and axes on the game-facing legacy snapshot describe the
  logical player, not a particular physical controller.

The assigned snapshot requires rc15 support. On older kernels, helpers fall
back to legacy pad snapshots and Player 1 keyboard state. Such kernels cannot
report exact keyboard/mouse connection inventory or provide the new kernel's
assignment routing. A missing keyboard inventory is treated as Player 1
available for this fallback. Upgrade the kernel for complete assigned input.
Home/Guide and active OS media chords remain reserved in both APIs. Pause and
resume clear transient state; controls held during reassignment are blocked
until released or returned to neutral.

## Raw events

`struct pin_event` fields: `type` (`PIN_EV_*`), `device`, `code` (HID usage),
`mods` (`PIN_MOD_CTRL`, `SHIFT`, `ALT`, `GUI`; left and right merged),
`value`, `value2`, `time_us`.

- `PIN_EV_KEY_DOWN`: `value` is the repeat count (0 = first press). Ignore
  `value > 0` if you do not want auto-repeat.
- `PIN_EV_KEY_UP`.
- `PIN_EV_PAD_BUTTON` / `PIN_EV_PAD_AXIS`: `device` = slot + 1, `code` =
  `PIN_PAD_*` / `PIN_PAD_AXIS_*`. `PIN_EV_DEVICE_ADDED` / `REMOVED` for pads:
  `device` = slot + 1, `code` = `PIN_PAD_KIND_*`.
- Lifecycle events: see the next section.

## Lifecycle events

These arrive in the same queue. The full rules are in
[architecture.md](architecture.md#lifecycle).

| Event | `value` | Do this |
|---|---|---|
| `PIN_EV_PAUSED` | | Stop game time, mute. Your next present/vsync blocks until resumed. |
| `PIN_EV_RESUMED` | µs spent paused/suspended | Resync timers. |
| `PIN_EV_QUIT_REQUEST` | grace period in ms | Save and exit before it runs out. |
| `PIN_EV_SUSPENDING` | | Flush saves now; you may never resume. |
| `PIN_EV_CARD_REMOVED` | | Exit (files are gone). |

A small handler with the hook:

```c
static uint64_t paused_us;

static void on_event(const struct pin_event *e)
{
    switch (e->type) {
    case PIN_EV_SUSPENDING:
    case PIN_EV_QUIT_REQUEST: save_game(); break;
    case PIN_EV_RESUMED:      paused_us += (uint32_t)e->value; break;
    }
}

int pin_main(int argc, char **argv)
{
    pin_input_event_hook = on_event;
    while (!pin_quit_requested()) {
        pin_input_update();
        double t = (pin_time_us() - paused_us) * 1e-6;   /* game time without pauses */
        /* ... */
    }
    return 0;
}
```

The `samples/saves` sample does the same with save files. The Quake port
(`ports/quake/src/pin_glue.c`) does it with `pin_input_poll()`.

## Rust

The `pinstant::input` module wraps all of this (`update`, `down`, `pressed`,
`released`, `quit_requested`, `paused`, `events()`) and `pinstant::input::pad`
(`connected`, `down`, `pressed`, `released`, `axis`, `state`). See [rust.md](rust.md).

