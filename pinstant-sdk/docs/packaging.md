# Packaging

A Pinstant package is one file, `<id>-<version>.tar.zst`, that holds the game
folder. `pin package` builds it; the console installs it into
`/pinstant/games/<id>/`.

## Package format

- A **ustar** tar compressed with **zstd** (level 19 by `pinpkg`).
- `manifest.json` is the **first** member, at the root.
- Then every other file, sorted by path.
- Deterministic: mtime 0, uid/gid 0, mode 0644, no user or group names. The
  same input gives the same tar.
- `manifest.json` lists every other file with its size and **sha256**. The
  console checks every file before it swaps a new version in.
- Files ending in `.pin-tmp` are left out.

What `pin build` stages in `build/pkg/` (the package contents):

```
manifest.json            from pin.json "manifest" + fields pin adds
game.elf                 the program
media/                   art (from build.media_dir, default media/)
licenses/pinstant-sdk.txt  the SDK's MIT licence (always added)
licenses/<file>          each file in build.licenses
<your data>              from build.data
```

An **engine-run game** (`"requires"` in the manifest, see
[making-an-engine.md](making-an-engine.md)) has no `game.elf` and no SDK
licence file: `pin build` only stages its `content` files (via
`build.data`), media and licences.

You can also build a package from any staged folder with
`python tools/pinpkg/pinpkg.py <folder> [-o out_dir]`, or only validate one
with `--check`.

## Manifest fields

`pin build` writes `manifest.json` from the `manifest` object in `pin.json`,
then validates it. Fields marked "pin" are filled in for you.

| Field | Required | Rules |
|---|---|---|
| `id` | yes | Reverse-DNS, lowercase `[a-z0-9-]` parts joined by dots, at least two parts, at most 64 characters. Permanent. Example `com.example.mygame`. |
| `title` | yes | 1..63 characters. |
| `version` | yes | Integer >= 1: a build number. **Strictly increasing.** Every rebuild you publish must bump it, even if only data changed. |
| `version_name` | yes | Free text shown to players, e.g. `"1.2.0"`. |
| `creator` | yes | `{"id": "...", "name": "..."}`, both non-empty. The id must be a creator you own on the marketplace. |
| `category` | yes | Free text, e.g. `"Arcade"`, `"Shooter"`, `"Puzzle"`. Shells are listed under Dashboards. |
| `age_rating` | yes | `{"system": "PEGI", "value": N}` with N one of 3, 7, 12, 16, 18. |
| `description` | yes | Store text, at most 4000 bytes. |
| `links` | no | List of `{"type": "...", "url": "..."}`. Use `"type": "source"` for a source code link (required for GPL games). |
| `license` | no | SPDX id of the game's licence, e.g. `"MIT"`, `"GPL-2.0-only"`, `"Proprietary"`. The marketplace warns if it is missing. |
| `type` | no | `"game"` (default), `"engine"` (runs games of a format, never shown as a game; [making-an-engine.md](making-an-engine.md)) or `"shell"` (an alternative dashboard, [making-a-shell.md](making-a-shell.md)). |
| `permissions` | no | List of `"storage.all"`, `"apps.manage"`, `"net"`, `"saves.all"`, `"system"`, `"input.inject"` (virtual input devices). Shells may request any; apps `"net"` and `"input.inject"`; engines only `"net"`; games none (v1). Need marketplace approval. |
| `provides` | engines | `[{"format", "name", "kind", "extensions", "format_api", "system"?}]`: `format` `[a-z0-9-]{1,32}`; `name` <= 31 chars; `kind` `"system"` (emulated hardware) or `"runtime"` (game data for an engine; default); `extensions` like `[".nes"]`; `format_api` >= 1. A `system` format also needs `"system": {"name", "maker", "year", "generation"?, "description", "media": {"icon","hero","logo","card"}}` with the art in the engine package (e.g. `media/systems/nes/icon.png`, 4a sizes). |
| `requires` | engine-run games | `{"format": "nes"}` (+ optional `"format_api"`). Such a game has **no** `entry`/`sdk_api`/`abi`. |
| `content` | engine-run games | Files the engine runs, main file first, relative paths inside the package. |
| `tags` | no | Up to 10 of `[a-z0-9-]{1,32}`, e.g. `["homebrew", "arcade"]`. `emulated` and `native` are derived by the marketplace and dashboard; don't list them. |
| `media` | yes (pin adds a default) | Art paths under `media/`. See [Art](#art). |
| `entry` | pin | `"game.elf"`. |
| `sdk_api` | pin | The ABI major the game was built for (1). |
| `abi` | pin | `{"major": 1, "minor": N}`: the oldest kernel ABI the program needs ([versioning.md](versioning.md)). `build.abi_min_minor` lowers `minor`. |
| `sdk_built` | pin | The exact SDK that built it, e.g. `"1.0.0-rc10+157.abcdef0"` (information; consoles and the store show it). |
| `sdk_min` | pin | The oldest SDK the project builds with: pin.json `"sdk_min"` (older projects: `"sdk"`), else the building SDK's version. |
| `sdk_version` | pin | The same as `sdk_min`, for older readers ([versioning.md](versioning.md)). |
| `files` | pin | `[{"path", "size", "sha256"}]` for every file except `manifest.json`. Any `files` in `pin.json` is replaced. |

## Versions

- `version` is the only thing that orders releases. The marketplace rejects a
  package whose `version` is not greater than every earlier upload of that id
  (`version_not_increasing`).
- Versions need not be consecutive.
- `version_name` is only for people.
- The package file name includes the version, so old builds in `dist/` are not
  overwritten.

## Deltas

You only upload full packages. When version N is published, the server builds
a **delta** from the previous published version to N and verifies it by
applying it. Consoles then download the smallest path:

- A delta, `<id>-<from>-<to>.delta.tar.zst`, holds `delta.json` (lists of
  added, removed, patched and unchanged paths), the new `manifest.json`,
  `files/<path>` for added files, and `patches/<path>.zst` for changed files
  (zstd `--patch-from` against the old file).
- The console asks for an update plan from its installed version. If the sum
  of the delta sizes is smaller than the full package and every link exists,
  it applies the deltas in order into `<id>.new`, checks every file's sha256
  against the final manifest, then swaps. Otherwise it downloads the full
  package.
- The server never builds skip-deltas; the console chains them.

To keep updates small:

- Keep big data in a few stable files. Do not re-pack data that did not change.
- Avoid embedding build timestamps or random bytes in files.
- Large files that change a little patch well (a patch needs the whole old
  file plus a window in RAM on the console).

## Art

One art set is used by the dashboard and by the store (PLATFORM_PLAN.md
section 4a). The packaged art lives in `media/` and is listed in
`manifest.media`:

```json
"media": {
  "icon": "media/icon.png", "hero": "media/hero.png", "logo": "media/logo.png",
  "card": "media/card.png", "cover": "media/cover.png"
}
```

| Key | Size | Rules | Required |
|---|---|---|---|
| `icon` | 512x512 | Opaque. The UI rounds the corners; no text needed. Used in grids, lists, quick resume and the overlay. | yes |
| `hero` | 1920x620 | Opaque. Key art with **no text or logo baked in**. Keep the subject in the **right two-thirds**: the left third sits under the title and buttons. Must still read when darkened. | yes |
| `logo` | up to 1280x400 | **Transparent** RGBA PNG, trimmed to its edges. The title as artwork, drawn over the hero. At least 16x16. | yes |
| `card` | 1280x720 | Opaque. May include the title. Dashboard tiles and store shelves. `banner` is an older alias for `card` (give only one). | yes |
| `cover` | 600x900 | Opaque. "Box art" for library views. | optional (falls back to `card`) |
| screenshots | 1920x1080 | PNG or JPEG. 3 to 10. Real in-game captures. | store only |
| video | MP4 (H.264) or WebM, at most 90 s, at most 1080p | Demo video. | store only |

- All packaged art is **8-bit PNG** (non-interlaced if it has an alpha
  channel). Sizes are exact; the server makes smaller variants itself.
- "Opaque" means no transparent pixels at all.
- Screenshots and video are **not** in the package. Put them in your project
  as `store/screenshots/*.png` (or `.jpg`) and `store/video.mp4` (or
  `store/video.webm`); `pin publish` uploads them. See
  [publishing.md](publishing.md).
- `media` may only hold the five keys above (plus `banner`). Paths must start
  with `media/`.

### Placeholders: `pin art`

```sh
pin art            # write placeholder art for any missing file
pin art --force    # overwrite all five with placeholders
```

`pin art` draws simple placeholder art at the exact sizes (no Pillow needed)
and makes `manifest.media` in `pin.json` list all five keys (an old `banner`
entry becomes `card`). `pin new` runs it for you. Replace the placeholders
with real art before you publish.

### Validation

`pin build` and `pin package` check the art and stop with a clear message if
it is wrong, for example:

```
pin: manifest: media.hero: is 1920x1080, must be exactly 1920x620 (PLATFORM_PLAN.md 4a)
pin: manifest: media.logo: must have a transparent background (RGBA PNG); it is drawn over the hero
```

The marketplace checks the same rules again on upload.

### Art variants: `--art NAME`

A project can ship more than one art set. `pin.json` `build.media_variants`
maps a name to a folder (and optionally a generator run first, a store
licence note, and a line appended to the description):

```json
"media_variants": {
  "official": {
    "dir": "art/official-media",
    "generate": ["python", "art/make_official_art.py"],
    "license_note": "Name, logo and artwork (c) Their Owner; not endorsed.",
    "description_append": "Name, logo and artwork (c) Their Owner; not endorsed."
  }
}
```

`pin build|package|run|publish --art official` stages that folder as
`media/` instead of `build.media_dir`; the default (`--art original`) uses
`media_dir`. `build.default_art` names the variant used when no `--art` is
given; if its generator fails there (a fresh clone without the source files),
pin warns and falls back to the original art, while an explicit `--art NAME`
fails instead. `pin publish` passes `license_note` to the store. The Quake port
uses this: `"default_art": "official"`, id Software's artwork (generated from
user-supplied files in `ports/quake/art/official/` or from the shareware
`pak0.pak`, never committed), so a plain `pin package ports/quake` keeps the
store art; `--art original` gives the CC BY art.

### Art licensing

- Art must be your own or properly licensed to you.
- Do not use third-party trademarks or logos you do not own (no publisher
  logos, console logos or game logos that are not yours).
- Record the licences of art and fonts you use, next to the source art in
  your project. Example: the Quake port sets its title in Pirata One and
  keeps the font's licence in `ports/quake/art/fonts/OFL.txt`. If a licence
  requires its notice to travel with the game, add it to `build.licenses`.

## Licences in the package

Every package gets `licenses/pinstant-sdk.txt` (the SDK's MIT notice)
automatically. Add your own and third-party licences with `build.licenses`.
See [publishing.md](publishing.md#licences).
