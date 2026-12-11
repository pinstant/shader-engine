# libpinshell

The shell service library: implements `include/pinstant/pin_shell.h` for a
dashboard built with the SDK (manifest `"type": "shell"`), on the kernel ABI
(`pin_abi.h`) and libpinsys. MIT.

## Use

```json
"manifest": { "type": "shell",
              "permissions": ["storage.all", "apps.manage", "net", "system"] },
"build":    { "libs": ["pinshell", "pinsys", "pgl"] }
```

```c
/* ui.c - includes only pin_shell.h (see the note below) */
#include <pinstant/pin_shell.h>

static void draw_busy_frame(void) { /* draw one frame; no new jobs */ }

void ui_init(void) { pin_shell_set_busy_hook(draw_busy_frame); }
void ui_frame(void)
{
    pin_shell_poll();              /* once per frame */
    /* read pin_shell_* state, draw */
}

/* main.c - includes pin.h; loop: pin_input_update(); ui_frame(); present */
```

Permissions: `storage.all` (card, installs, sign-in file), `apps.manage`
(app list, launch, suspend), `net` (store), `system` (optional: reading the
server setting, clock anchoring).

Since `pin_shell.h` DRAFT 0.3 it can be included together with `pin.h` /
`pin_abi.h`: its card and network structs are `struct pin_shell_card_info` and
`struct pin_shell_net_info`, and the `PIN_CARD_*` states are the ABI's own
values. 0.3 also adds `pin_shell_time()` (UTC seconds, 0 = unknown).

## Behaviour

- **One thread, nothing blocks in browsing.** Store lists, details, creators,
  the library and all art are GET requests on libpinsys' non-blocking HTTP
  client, driven by `pin_shell_poll()`. At most 6 requests (3 for images) are
  in flight.
- **Jobs** the user starts (install inbox, get / update a game, sign-in start
  and its polls every `interval` s, sign-out) run one at a time inside
  `pin_shell_poll()` through the blocking libpinsys calls. libpinsys calls the
  busy hook every ~30 ms; libpinshell keeps browsing/art going in that hook and
  then calls yours. Your hook must not start jobs or call `pin_shell_poll()`
  (a nested call returns immediately).
- **Card**: the kernel's `card_info` (format/adopt are kernel jobs: progress in
  `pin_shell_job_progress()`). `inbox_count` counts `pinstant/inbox/*.tar.zst`
  (every 5 s and on card changes). While the inbox installs, the card reads
  `BUSY` / "Installing games...".
- **Installed apps**: the kernel's `app_scan` list plus game folders in
  `pinstant/games/` it does not know yet (installed after the card was
  mounted); fields from each `manifest.json`, `last_played` from
  `pinstant/state.json` (written by `pin_shell_launch`). `pin_shell_app_art`
  decodes `media.<kind>` (`banner` = `card`) on first use and caches it until
  the list changes (`pin_shell_apps_generation()`).
- **Store art** (`pin_shell_store_art`): the small variants the API lists
  (icon 256, card 640, cover 300, hero 960, logo half; PNG or JPEG). Images are
  fetched most-recently-asked first; one is decoded per poll; up to 48 MB of
  decoded art is kept (least recently used dropped first). A `pixels` pointer
  is valid until the next `pin_shell_poll()`: ask again every frame. A game id
  the library has not seen in any list triggers a detail fetch for its URLs.
- **Detail** screenshots are the 640x360 thumbnails; `video_url` is absolute.
- **Downloads**: `pin_shell_store_get` adds the game to the library (when
  signed in) and, with a ready card, downloads the full package with byte
  progress, then installs it (`INSTALLING`, permille). `pin_shell_store_update`
  (and get on an installed game) uses `pinsys_update_game` (deltas when
  smaller), which reports no byte progress: `DOWNLOADING` at 0 until the
  install starts.
- **Account**: the device-code flow of libpinsys; the token is stored in
  `pinstant/account.json`, so a ready card is needed to sign in. A 401 from the
  library signs the console out.

## Server

The configured default store (entry0 of the libpinsys store list) is authoritative.
After initialization and delayed store-list loading, diagnostics follow that
entry's URL, including custom defaults. Selecting another store for a request
does not change the displayed default or the configured list.

Legacy bootstrap, used before the list is available:

1. kernel setting `x-<shell id>.server` (needs `system` permission);
2. else `server` in the legacy `pinstant/account.json` mirror;
3. else `https://pinstant.ezmuze.co.uk`.

Protected migration is owned by libpinsys. If its backup/write is refused,
diagnostics retain the actual original selection; the shell does not force a
new URL or rewrite settings, accounts or custom origins.

## Tests

`python tests/host/run_pinshell_tests.py [--server URL]` builds libpinshell
for the host (`tests/host/build_pinshell.sh`, with `host_abi.c` +
`host_shell_abi.c`) and checks installed apps + art on a fake card, store
browse / detail / art / creators, a real download + install, and the start
of the sign-in against the live marketplace.

`python tests/host/run_shell_bridge_tests.py` covers store bridges through
this library: package install to store entry, browse, prepare and install,
updates, privacy, uninstall (see `docs/store-bridge.md`).

## Files

- `shell_bridge.c` - store bridges: the `bridge://` scheme, script states and their limits, store entries for installed bridge packages, update cadence. Needs `pinbridge` and `pinlua` at link time (`pin` adds them for `pinshell`)

- `shell_core.c` - setup, poll, busy hook, card, installed apps, launch, suspend, network
- `shell_store.c` - async HTTP, store, art cache, detail, creators, library, account, downloads
- `shell_abi.c` - the only file that includes `pin_abi.h` (wrappers, see `pinshell_int.h`)
- `shell_image.c` + `stb_image.h` - PNG/JPEG decoding (stb_image v2.34, Sean Barrett, MIT / public domain; built static)
