# Making a shell

A **shell** is the program the console runs when no game is running: the
dashboard. On Pinstant the dashboard is an ordinary SDK app with
`"type": "shell"` in its manifest. It is built with `pin build` like any game,
can be updated through the marketplace, and can be replaced by your own
(PLATFORM_PLAN.md sections 6b and 6c).

**Kernel = mechanism, shell = policy.** The kernel keeps drivers and the thin
ABI. Everything with policy (store, installs, updates, sign-in, save sync)
lives in the MIT library **libpinsys**, which any shell links.

- Minimal example: [`samples/shell`](../samples/shell). It lists installed
  apps, launches one, resumes or quits a suspended game, installs the inbox,
  and shows why it was started.
- The official dashboard is the independent Pinstant Dashboard project (composition path `dashboard/`, app ID `org.pinstant.dashboard`). It builds exclusively against the SDK; its optional firmware fallback uses the same source.

## Manifest

```json
"manifest": {
  "id": "com.example.myshell",
  "type": "shell",
  "permissions": ["storage.all", "apps.manage"],
  ...
},
"build": { "libs": ["pinsys"], ... }
```

| Permission | Unlocks |
|---|---|
| `storage.all` | `PIN_ROOT_CARD` (whole card, read-write), `card_info`, `card_format`, `card_adopt`, card events. libpinsys needs it for installs and downloads. |
| `apps.manage` | `PIN_ROOT_APPS` (all installed apps, read-only), `app_scan`, `app_launch`, `app_suspended`, `app_resume`, `app_quit_suspended`. |
| `net` | `net_*` sockets and DNS/mDNS. libpinsys needs it for the marketplace. |
| `saves.all` | `PIN_ROOT_SAVES` (every game's save folder). libpinsys needs it for save sync. |
| `system` | settings, reboot/power off, `time_set_utc`. |

Ask only for what you use. Permissions are only allowed with
`"type": "shell"` in v1, and the marketplace holds shells and any package with
permissions for **admin approval** before they are listed.

A call without its permission returns `PIN_E_ACCES`. Check what you got with
`pin_boot_info()->permissions` or `sys_permissions()`.

## How a shell runs

1. **Boot.** The kernel starts the shell named in the `shell` setting if it is
   installed and valid, else the newest installed `org.pinstant.dashboard`,
   else the **built-in shell** embedded in the kernel image (so the console
   works without a card).
2. The shell runs its UI loop like a game (`pin_input_update`, draw, present).
3. **Launch.** `app_launch(id, args, PIN_LAUNCH_F_NONE)` does not return on
   success. The kernel unloads the shell, runs the app, and when it ends
   starts the shell again. Only one program is in memory at a time.
4. **Restart.** The new shell instance reads `struct pin_boot`:
   `launch_reason`, `last_app_id`, `last_exit_code`.
5. Keep your state (selection, scroll position, settings) in your save folder,
   because each restart is a fresh process.

```c
const struct pin_boot *b = pin_boot_info();
switch (b->launch_reason) {
case PIN_LAUNCH_NORMAL:        /* boot */ break;
case PIN_LAUNCH_APP_EXITED:    /* b->last_app_id ended with b->last_exit_code */ break;
case PIN_LAUNCH_APP_CRASHED:   /* fault or timeout, last_exit_code < 0 */ break;
case PIN_LAUNCH_RECOVERY:      /* built-in shell forced */ break;
case PIN_LAUNCH_APP_SUSPENDED: /* b->last_app_id is frozen in RAM */ break;
}
```

### Crash fallback and recovery

If a shell crashes 3 times in a row, or the player holds **Esc** at boot, the
kernel starts the built-in shell with `PIN_LAUNCH_RECOVERY`. A broken
third-party shell therefore cannot lock the player out.

With a system drive (USB key labelled `PINSTANTSYS`, kernel `USE_SYSDRIVE=1`)
shells live in `system/shells/<id>/<version>/` and `system/shell.json` picks
one. When none can run (not installed, sha256 mismatch, crashed 3 times, Esc
at boot) the kernel shows its **recovery screen**, which downloads and
installs the latest `org.pinstant.dashboard` from the default store.

### Deploying the dashboard: the core image

The dashboard is not part of the OS image. To ship a new dashboard, publish a
new `org.pinstant.dashboard` version (a `type: "shell"` package) to the store.
Consoles pick it up on their update check, and a fresh key installs it on
first boot. The recovery screen does this:

1. `GET <default store>/api/v1/system/updates?shell=<id>:<installed or 0>&os=org.pinstant.os:<v>&channel=dev`
   with `X-Pinstant-ABI` ([marketplace-api.md](marketplace-api.md)). The
   default store is entry 0 of `system/stores.json`; without that file it is
   the built-in default, `https://pinstant.ezmuze.co.uk`.
2. Download `shell.latest.full.url` to `system/tmp/` and check its size and
   sha256.
3. Unpack it (zstd + tar) into `system/tmp/unpack/`. Paths must be relative
   with no `..`. Every file except `manifest.json` must match the manifest's
   size and sha256, and the manifest must list every file.
4. Rename the folder to `system/shells/<id>/<version>/`, write
   `system/shell.json` = `{"shell": "<id>", "version": "latest"}`, and start the
   shell.

If there is no network, the screen says it is waiting for the network and
tries again every 5 seconds. Each step is logged to `system/update.log`.

`tools/mkbootdrive` builds the **core image**, which is a key with no
dashboard:

```sh
# stage a core tree (firmware + LICENCE.broadcom/COPYING.linux, config.txt, tryboot.txt,
# os/current/kernel8.img + os.json, empty system/, core.json, README.txt)
python tools/mkbootdrive/mkbootdrive.py stage OUT --core --firmware FW --kernel kernel8.img --os-version 3
# the same, zipped for the store's download page: dist/core-3.zip
python tools/mkbootdrive/mkbootdrive.py core-zip --firmware FW --kernel kernel8.img --os-version 3     --os-version-name 2026.12.05 --channel dev
```

The core image has no `system/shell.json`, `system/stores.json` or
`system/remote.json` (so remote tools are off) and never contains `pak0.pak`.
`FW` must contain the Raspberry Pi firmware and its licence files
(`LICENCE.broadcom` and `COPYING.linux` from raspberrypi/firmware `boot/`).
People unzip it onto the root of a FAT32 key labelled `PINSTANTSYS`; the
zip's `README.txt` explains how. The store serves it at
`/downloads/core.zip` ([marketplace-api.md](marketplace-api.md)).

**One SD card instead of a key** (the console's single layout, console repo
`docs/single-drive.md`). The card has an MBR with two partitions:
- partition 1: FAT32, labelled `PINSTANTSYS`, 2 GiB, the same tree as a key;
- partition 2: the games, labelled `PINSTANT`.

A console that boots from such a card uses partition 1 as its system drive and
partition 2 as its game card. "Erase games" formats partition 2 only.

```sh
# a raw image for rpi-imager or Etcher (core tree, or --tree OUT from `stage`); p2 = the rest
python tools/mkbootdrive/mkbootdrive.py sd-image dist/pinstant-sd.img --size 8G --firmware FW --kernel kernel8.img --os-version 3
# or partition a real card on Windows: prints the elevated PowerShell (checks name, size, bus first)
python tools/mkbootdrive/mkbootdrive.py sd-format-cmd N --name "<Get-Disk FriendlyName>" --size <bytes>
python tools/mkbootdrive/mkbootdrive.py write OUT P:     # P: = partition 1 (PINSTANTSYS)
```

`sd-image` makes partition 2 an empty FAT32 volume. `sd-format-cmd` uses
FAT32 for cards up to 32 GB and exFAT above that. Partition 1 needs at least
65525 clusters to be FAT32 (2 GiB with 4 KB clusters has 524k).

## ABI calls for shells

Full signatures: [abi-reference.md](abi-reference.md#app-appsmanage).

| Call | Use |
|---|---|
| `app_scan(out, max, first)` | List installed apps (`pin_app_entry`: id, type, playable, version, sdk_api, requested permissions). Call in a loop with `first` until it returns 0. |
| `app_launch(id, args, flags)` | Run an app. Returns only on error. |
| `app_suspended(id)` | 1 and the id if a game is suspended, else 0. |
| `app_resume()` | Return to the suspended game. Returns only on error. |
| `app_quit_suspended(grace_ms)` | Ask the suspended game to quit (it gets `QUIT_REQUEST` and may save), wait, return its exit code. |
| `card_info(out)` | Card state, size, free space, label, job progress. Watch `generation` or `PIN_EV_CARD_CHANGED`. |
| `card_format(flags)` | **Erases the card.** Async; `PIN_EV_JOB_DONE` at the end. Ask for an explicit two-step confirmation first. |
| `card_adopt(flags)` | Create `/pinstant` on a FAT/exFAT card and keep its files. Async. |
| `sys_setting_get/set` | `shell`, `language`, `timezone`; your own keys as `x-<shell id>.<name>`. |
| `sys_reboot(how)` | Reboot or power off. |
| `fs_*(PIN_ROOT_SYSTEM, ...)` | (rc5, `system`) The system drive's `/system/` folder: `shell.json`, `shells/<id>/<version>/`, `config/`, `stores.json`. `PIN_E_GONE` without a system drive. |
| `remote_status` / `remote_set_enabled` / `remote_client` / `remote_revoke` | (rc5, `system`) Settings > Remote tools: on/off, pairing code, paired PCs. |

Card states to handle: no card, busy, unreadable (offer Format), foreign
(offer "Use this card" or Format), ready, newer (read-only), error.

Launching another game while one is suspended: ask the player to quit the
suspended one first (`app_quit_suspended`). Only one game can be suspended.

### Dashboard versions and restart

A shell installed on the system drive lives in
`system/shells/<id>/<version>/` (one folder per installed version, named by
the manifest's integer `version`). `system/shell.json` picks the one to start:

```json
{"shell": "org.pinstant.dashboard", "version": "latest", "pinned": false}
```

`"latest"` starts the newest installed version that verifies; a number
(`"pinned": true`) starts that version, falling back to the newest if it
fails. A shell changes this file through `PIN_ROOT_SYSTEM` (write
`shell.json.pin-tmp`, sync, rename) and then **restarts by exiting**: the boot
flow starts the active version again. libpinshell's
`pin_shell_version_*` and `pin_shell_restart_shell()` (pin_shell.h 0.7) do
exactly this. Every version shares `system/config/`; only ever add keys
there.

### Sign-ins survive a reboot

libpinsys keeps the store list and the per-store sign-ins (device tokens) in
`system/stores.json` on the system drive when there is one, else in
`pinstant/system/stores.json` on the card (`pinsys_stores_location()`). The
first time a system drive is present the card's file is copied there. Writes
are atomic, and a `stores.json.pin-tmp` left by a power cut is picked up.
When neither place can be read at `pinsys_init()` (the card is still
mounting), `pinsys_poll()` loads the list as soon as one can. A shell that
only has `net` can still read and write `stores.json` (and nothing else) on
the system drive.

## libpinsys

Header: [`<pinstant/pinsys.h>`](../include/pinstant/pinsys.h). Link with
`"libs": ["pinsys"]`.

- One thread. Calls marked blocking run until done but call the busy hook
  (`pinsys_set_busy_hook`) about every 30 ms, so you can draw a progress frame
  and poll input.
- Returns 0 or more on success, a negative `PINSYS_E_*` or `PIN_E_*` code on
  failure. `pinsys_last_error()` gives a readable message;
  `pinsys_last_status()` the last HTTP status.
- Card paths are relative to the card root, e.g. `pinstant/cache/x.tar.zst`.

| Area | Functions |
|---|---|
| Setup | `pinsys_init(server)` (NULL = default server; loads `pinstant/account.json`; anchors the clock from every response), `pinsys_set_busy_hook`, `pinsys_poll()` (once per frame), `pinsys_last_error`, `pinsys_last_status` |
| Raw API | `pinsys_api(method, path, json_body, auth, &out, &len)` |
| Downloads | `pinsys_download(url, dest, size, sha256_hex, &progress)`: resumable (keeps a `.part` file), verifies size and sha256 |
| Installs | `pinsys_install_package(pkg, flags, id_out, &progress)` (via `<id>.new` and a swap, every sha256 checked; `PINSYS_INSTALL_FORCE` allows same or older), `pinsys_install_inbox`, `pinsys_uninstall(id, with_saves)`, `pinsys_installed_version(id)` |
| Updates | `pinsys_update_game(id, &progress)` (asks the server, applies chained deltas or a full package; returns the new version, 0 if up to date), `pinsys_apply_deltas(id, deltas, count, &progress)`, `pinsys_get_game(id, &progress)` (new install) |
| Sign-in | `pinsys_signin_start(client_name, &s)` (device code: show `s.user_code` and `s.verification_url`), `pinsys_signin_poll(&s)` every `s.interval_s` (0 = signed in, `PINSYS_E_PENDING`, `PINSYS_E_DENIED`), `pinsys_signed_in`, `pinsys_user_name`, `pinsys_signout` |
| Save sync | `pinsys_sync_saves(id)`, `pinsys_sync_all()`: two-way sync, newest wins, loser kept as `<path>.conflict-<unix>`. Run it after a game exits, at boot and every few minutes ([files-and-saves.md](files-and-saves.md#cloud-save-sync)). |
| Card helpers | `pinsys_card_mkdirs`, `pinsys_card_rmtree`, `pinsys_card_write` (atomic), `pinsys_card_read`, `pinsys_sha256_file` |

libpinsys error codes: `PINSYS_E_HTTP` (-100), `STATUS` (-101), `FORMAT`
(-102), `VERIFY` (-103), `AUTH` (-104), `PENDING` (-105), `DENIED` (-106),
`OLDER` (-107), `CONFLICT` (-108).

Network note: libpinsys uses the ABI `net_*` calls. On the v1 kernel those
return `PIN_E_NOSYS` until the network is wired to the ABI, so store, sign-in
and sync calls fail there for now. Card installs (`pinsys_install_inbox`,
`pinsys_install_package`) work without a network. The marketplace HTTP API is
described in [marketplace-api.md](marketplace-api.md).

Host tests for libpinsys run on a PC: `python tests/host/run_pinsys_tests.py`.

## pin_shell.h (draft)

[`<pinstant/pin_shell.h>`](../include/pinstant/pin_shell.h) is a **draft**
(0.7) of a higher-level, non-blocking shell service interface: card state and
jobs, installed apps with decoded art, launch, suspend, network, account,
store browsing, library and downloads, all polled once per frame. It was
written for the dashboard UI, which today runs inside the console kernel.
The SDK implements it in `runtime/libpinshell/` (link with
`"libs": ["pinshell", "pinsys", "pgl"]`; see its
[README](../runtime/libpinshell/README.md)). The interface is still a draft
and may change. It can be included together with `pin_abi.h` (its card and
network structs are `pin_shell_card_info` / `pin_shell_net_info`; the
`PIN_CARD_*` states are shared). 0.7 adds dashboard versions
(`pin_shell_version_*`, `pin_shell_restart_shell`) and remote tools
(`pin_shell_remote*`), implemented in `runtime/libpinshell/shell_system.c` on
ABI 1.0-rc5. Store-only versions (download before pinning) are not
listed yet.

## Honest note on security

v1 permissions are **checked at the ABI, not enforced by hardware**. Every
program runs at EL2 in one address space. A malicious shell or game could
bypass the checks and touch hardware directly. That is why shells and
permissions need marketplace approval. Real enforcement (apps at EL0 with
their own page tables) is a later kernel milestone.

## Checklist

- [ ] `"type": "shell"`, only the permissions you need, `"libs": ["pinsys"]` if used.
- [ ] Handles every `launch_reason`, shows the last app's exit status.
- [ ] Shows and handles a suspended game (resume, quit before launching another).
- [ ] Handles every card state; Format needs a two-step confirmation.
- [ ] Draws progress from the busy hook during blocking libpinsys calls.
- [ ] Keeps its own state in its save folder.
- [ ] Never assumes the network is up.

## Installed artwork and large catalogs

Use pin_shell_app_count and pin_shell_app_get to walk the full catalog; do not impose a fixed game count. pin_shell_app_art_revision returns a stable per-artwork content identity for cache keys (from the package file hash, with a path/version fallback for older manifests). Key by app ID, art kind, revision and target size. pin_shell_app_art returns a borrowed decoded image; copy or prepare any needed pixels before the next art request or catalog refresh. The SDK bounds decoded image memory with an LRU and retains unchanged assets during rescans.
