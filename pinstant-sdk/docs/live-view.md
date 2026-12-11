# Live view (PLV1)

`<pinstant/pin_live_view.h>` is an optional side table for **shells**. It lets
the dashboard show where a suspended game stopped, and place the picture of
the game frozen in memory anywhere on screen while the dashboard is in front.
It is separate from ABI 1: nothing in `struct pin_abi` changed, and a console
without it returns NULL.

```c
const struct pin_boot *b = pin_boot_info();
const struct pin_live_view_api *lv =
    (const void *)b->get_abi(PIN_LIVE_VIEW_ABI, sizeof *lv);   /* "PLV1" */
if (!lv) { /* older console: show artwork */ }
```

Only a program started as a shell is given the table. Call it from the main
context.

## The still of a suspended game

Every time a game is frozen the kernel keeps its last frame. When the
snapshot reaches the game card, a 960x540 copy is written beside it, so the
picture is there after a restart and after a system update. It goes when the
snapshot goes (quit, ended, replaced, deleted).

`app_suspend_list()` marks an entry that has one with `PIN_SUSPEND_F_STILL`
in `_reserved[0]`.

```c
struct pin_live_still st = { .size = sizeof st };
if (lv->still_info(id, &st) == 0) {
    uint32_t *px = malloc((size_t)st.stride * st.height);
    if (lv->still_read(id, px, st.stride * st.height, &st) == 0) {
        /* XRGB8888, top row first, st.width x st.height, no row padding */
    }
}
```

| Result | Meaning |
|---|---|
| `0` | `*out` is filled; `still_read` also copied the pixels |
| `PIN_E_NOENT` | no still for this game: show its artwork |
| `PIN_E_NOSPC` | the buffer is too small; `*out` says what is needed |
| `PIN_E_IO` | the file was damaged; it has been removed |
| `PIN_E_INVAL` | not a game id |

Read the size from `*out`; do not assume 960x540. `PIN_LIVE_STILL_MEMORY` in
`flags` says the picture is from the last freeze and newer than the card's.
`still_read` reads and unpacks a file: call it once per game and keep the
result, not every frame.

A still can outlive the game it shows: after a system update the snapshot may
no longer resume. `app_suspend_list()` is what says whether it can.

## The picture of the game frozen in memory

`info()` describes the game held in memory (hold Home). With
`PIN_LIVE_F_VIEW` the kernel holds its last frame at full size and can show
it as a display plane:

```c
struct pin_live_info inf = { .size = sizeof inf };
lv->info(&inf);
if (inf.state == PIN_LIVE_FROZEN && (inf.flags & PIN_LIVE_F_VIEW)) {
    struct pin_live_place pl = { .size = sizeof pl, .flags = PIN_LIVE_PLACE_UNDER,
                                 .x = 96, .y = 652, .w = 384, .h = 216, .alpha = 255 };
    lv->place(&pl);
}
```

- The rectangle is in screen pixels (`view_w` x `view_h`), must lie inside the
  screen and be at least `min_w` x `min_h`.
- It takes effect with the caller's next `display_commit`, on the same
  vblank as that commit's planes, and stays until changed. `w = 0` hides it.
- `PIN_LIVE_PLACE_UNDER` puts it below the shell's planes. The shell then
  commits a `PIN_FMT_ARGB8888` plane (straight alpha) with alpha 0 where the
  picture should show. With pgl: set `pgl_plane_alpha = 1` and write the
  frame's alpha deliberately (`glColorMask`), because ordinary blending
  leaves it anywhere. Without the flag the picture is above the shell's planes.
- `PIN_E_NOENT`: there is no view; draw the still instead. `PIN_E_INVAL`: the
  rectangle is outside the screen or too small.
- When the shell ends (the game resumes, or another program starts) the view
  ends with it. The kernel keeps the last picture on screen until the next
  program's first frame.

The dashboard uses this for the morph between a game's card and the whole
screen. For a game suspended on the card there is no view: it draws the still
into the same rectangle.

## The game's sound

`audio(mode, ramp_ms)` sets how the game is heard: `PIN_LIVE_AUDIO_OPEN`,
`PIN_LIVE_AUDIO_MUFFLED` (low-passed and quieter) or `PIN_LIVE_AUDIO_CLOSED`
(swept shut, then silent), reached over `ramp_ms`. `PIN_E_NOSYS` on a console
without the filter, `PIN_E_NOENT` with no game.

## Reserved

`focus()` and `checkpoint()` return `PIN_E_NOSYS`. They, `PIN_LIVE_RUNNING`,
and the events `PIN_EV_BACKGROUNDED` (43), `PIN_EV_FOREGROUNDED` (44) and
`PIN_EV_VIEW_CHANGED` (45) are for a game that keeps running under the
dashboard. No console sends them yet; a game may handle them now and will
simply never see them.

## Test

`bash tests/host/run_live_view_test.sh` checks the layout and the call shapes.
