# Publishing

Games reach players through the Pinstant marketplace. You upload full
packages; the server checks them, builds update deltas and lists the game.
The full HTTP API, every server check and the `pinpub` reference are in
[marketplace-api.md](marketplace-api.md).

## One-time setup

1. Sign up on the marketplace web UI and create an **API token**
   (Account page).
2. Store the token for `pinpub`:

   ```sh
   python tools/pinpub/pinpub.py login --token pst_...
   python tools/pinpub/pinpub.py whoami
   ```

   This signs in to the public store, the default (see
   [Channels](#channels-dev-builds-and-releases)). Tokens are saved per server in `~/.config/pinpub/config.json`
   (`%APPDATA%\pinpub\config.json` on Windows). `PINPUB_TOKEN` and
   `PINPUB_SERVER` override them, which is handy in CI and for agents.
3. Register a **creator** (the name your games appear under). The creator id
   is permanent and must match `manifest.creator.id`:

   ```sh
   python tools/pinpub/pinpub.py creator create --id my-studio --name "My Studio"
   ```

## Channels: dev builds and releases

Everything goes to the **public store** (`https://pinstant.ezmuze.co.uk`).
Each game version is on one of two channels:

| Channel | Who sees it | Review |
|---|---|---|
| **dev** (the default for `pin publish` and `pinpub publish`) | consoles in **developer mode**, and website users who tick "Show dev builds" | none, unless the version asks for privileged permissions or is a dashboard |
| **release** | every console and visitor | an admin approves it first |

```sh
pin publish                          # dev channel: test it on a developer-mode console
pin publish --channel release        # release: ask the user first, every time
pinpub promote <game_id> <version>   # dev -> release (waits for an admin; admins: at once)
```

- `pin publish` prints the store and channel before uploading, e.g.
  `pin: publishing to store "pinstant" (https://pinstant.ezmuze.co.uk), channel: dev`;
  pinpub prints `pinpub: store: <url>, channel: dev` (RELEASE in capitals
  for a release) before every command that changes something.
- A console in developer mode (Settings > System > Developer mode) sends
  `X-Pinstant-Channel: dev`; it lists dev builds marked "DEV" next to
  releases. A console that leaves developer mode keeps its dev builds and
  updates them only when a newer release exists.
- **Your own versions awaiting approval:** signed in as the game's
  publisher (website or console), you see them marked "Awaiting approval"
  and can install them on your own consoles. Nobody else sees them.
  Rejected versions are listed on the game page with the admin's reason.
- The former default NAS store (`http://store.local:8095`) is retired.
  Use the public default, or explicitly select a configured custom store.
- pinpub keeps one token per server, so a token is only ever sent to the
  store it came from.

## `pin publish`

```sh
pin publish                    # in the project folder; the public store's dev channel
pin publish --channel release  # a release (needs approval; ask the user first)
pin publish path/to/project --server http://host:8095
```

Extra arguments after the project folder are passed to every `pinpub` call.
`pin publish` does this:

1. `pin package` (build, validate, write `dist/<id>-<version>.tar.zst`).
2. `pinpub game update --from build/pkg/manifest.json`. If that fails (the
   game does not exist yet), `pinpub game create --from ...`. This sets the
   store metadata (title, category, age rating, description, links, licence).
3. `pinpub publish dist/<id>-<version>.tar.zst`. The packaged art in `media/`
   becomes the store art when this version is published.
4. If `store/screenshots/*.png` or `*.jpg` exist: clear the store's
   screenshots, then upload each one (sorted by file name). They replace the
   old set.
5. If `store/video.mp4` or `store/video.webm` exists: upload it.
6. Prints `pin: published <id> v<version>`. Check the result with
   `pinpub status <id>`.

Screenshots must be 1920x1080 (3 to 10); the video at most 90 s and 1080p.
See [packaging.md](packaging.md#art).

## Publishing to other stores

A console can use several stores (PLATFORM_PLAN.md 7a). Ours is the
default, and anyone can run their own (the server is self-hostable). The
same package can go to any store, and each store reviews it itself.

```sh
pin stores list                                  # * marks the default for pin publish
pin stores info https://games.example.org        # shows GET /api/v1/store (name, operator, terms)
pin stores add example https://games.example.org # refuses if the identity can't be fetched (--force)
pin stores login example --token <TOKEN>         # a token from that store's web UI
pin publish --store example                      # or --store https://games.example.org
pin stores default example                       # make it the default
```

- The store list lives in your user config folder
  (`%APPDATA%\pinstant\stores.json` or `~/.config/pinstant/stores.json`),
  never in a project, because it holds tokens.
- The default `pinstant` entry (the public store; `public` is another
  name for it) can't be removed.
- `pin publish --store X` runs pinpub against that store's URL with that
  store's token. Without a stored token, pinpub's own login is used.
- Creator ids, game ids and versions are per store. Register your creator on
  each store.
- **A console updates an installed game only from the store it was
  installed from** (its `origin`). The same game id on two stores is two
  separate listings. Cloud saves sync with the origin store's account.
- Keep `version` increasing on every store you use, so a player who switches
  a game's origin later still gets a newer build.

## Versions

- Every package you upload must have a higher `version` than any earlier
  upload of that id. Bump `manifest.version` in `pin.json` for **every**
  rebuild you publish. Otherwise the upload fails with
  `version_not_increasing`.
- The server builds a delta from the previous published version, verifies
  it, and offers it to consoles as an update. If delta building fails, the
  version is still published and consoles download the full package.

## Review and approval

- Ordinary games are published as soon as the upload passes the checks.
- A package with `"type": "shell"` or any `permissions` is stored as
  `pending_approval`. It is not listed, not offered as an update and not
  downloadable until an admin approves it.
- Admins can hide games and creators.

## What the server checks

In short (the full table is in
[marketplace-api.md](marketplace-api.md#what-the-server-checks-on-upload)):
valid zstd + ustar; a valid manifest; every file listed with the right size
and sha256; safe paths; `sdk_api` supported; `entry` is an AArch64 static PIE;
you own the creator; `version` increases; GPL-family licences have a source
link; art sizes; at most 4 GiB.

## Licences

**Games can use any licence**, open or closed. Set it as an SPDX id in
`manifest.license` (`"MIT"`, `"GPL-2.0-only"`, `"Proprietary"`, ...).

- **The SDK is MIT.** Its notice is embedded in every package automatically
  as `licenses/pinstant-sdk.txt`. That satisfies the MIT notice requirement
  for the SDK code linked into your `game.elf`. Do not remove it.
- **Add other licence files** with `build.licenses` in `pin.json` (your own
  licence, third-party code, data, music, fonts). Each file is copied into
  `licenses/` by name.
- **GPL games must make their full source available** to everyone who gets
  the game. Put a `{"type": "source", "url": "..."}` entry in `links`; the
  marketplace rejects GPL-family packages without one
  (`source_link_required`). The source must include everything needed to
  rebuild the game, including the SDK version you used (the SDK is MIT, so
  combining it with GPL code is fine). See
  [ports/quake/README.md](../ports/quake/README.md) for an example.
- Third-party data (for example game data files under their own licence)
  needs its own licence file and permission to redistribute.
- Art must be your own or properly licensed
  ([packaging.md](packaging.md#art-licensing)).

## Doing it by hand

`pin publish` is a wrapper. You can run the same steps yourself:

```sh
pin package
python tools/pinpub/pinpub.py game create --from build/pkg/manifest.json    # first time
python tools/pinpub/pinpub.py publish dist/com.example.mygame-3.tar.zst
python tools/pinpub/pinpub.py media upload com.example.mygame screenshot shot1.png --caption "Level 1"
python tools/pinpub/pinpub.py status com.example.mygame
```

Every `pinpub` command supports `--json` and has clear exit codes
(0 ok, 1 local error, 2 not signed in or not allowed, 3 rejected by
validation, 4 server or network error).
