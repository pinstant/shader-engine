# Libraries

Pinstant games can depend on libraries from the store's **library registry**:
zlib, miniz, stb_image, stb_truetype, stb_vorbis, cJSON, Lua and more over
time. `pin` resolves the versions, locks them in `pin.lock`, downloads and
checks the source, builds it with your SDK and toolchain, links it
statically, and puts every library's licence and a credits file into your
package. (Design and rationale: `libraries-design.md`.)

Libraries are **source packages**: nothing is a prebuilt binary, so every
library is compiled for the exact SDK and flags your game uses.

## Using libraries

```sh
pin search json                  # what is there
pin info lua                     # versions, SDK ranges, CI test results
pin add lua zlib@^1.3 stb_image  # adds to pin.json, resolves, writes pin.lock, downloads
pin libs                         # what is locked (pin libs --tree: who needs what)
pin build                        # builds the libraries (cached) and your game
pin update                       # newest versions allowed by pin.json (pin update lua: just lua)
pin remove zlib
```

`pin add` records the newest compatible version as `^x.y.z` unless you
give a range. Your code includes the library's headers directly
(`#include <lua.h>`, `#include <zlib.h>`, `#include <stb_image.h>`); the
include paths and defines come from the library.

### `pin.json`

```json
"dependencies": {
  "lua": "^5.4",
  "zlib": {"version": "^1.3", "features": ["gz"]},
  "miniz": {"version": "^3.0", "default-features": false},
  "mylib": {"path": "../mylib"},
  "cjson": {"version": "^1.7", "cflags": ["-DCJSON_NESTING_LIMIT=64"]}
},
"overrides": {"zlib": "../zlib-patched"}
```

- Ranges: `^1.3` (>=1.3.0, <2.0.0), `~5.4` (>=5.4.0, <5.5.0), `=1.3.1`,
  `>=1.0, <2.0`, `*`. One version of each library per game.
- `features` turns on optional parts of a library; `default-features: false`
  drops its defaults.
- `path` uses a local library folder (one with a `lib.json`); `overrides`
  swaps a registry library (also when another library depends on it) for a
  local folder, e.g. to test a fix.

### `pin.lock`

Commit `pin.lock`. It pins every library (also indirect ones) to a version,
revision and sha256, and records the store it came from, so a build next
year gets the same bytes. `pin build --locked` (for CI) fails instead of
re-resolving when `pin.lock` is missing or out of date. A version that is
later yanked from the store keeps working for games that already locked it.

### SDK compatibility

Each library version declares the SDK range it supports, and the store's CI
records which SDK versions it was actually tested with. `pin` only picks
versions whose range includes your SDK and that have not *failed* with it;
a version not tested with your SDK yet is allowed with a warning.

### Offline and vendored builds

`pin vendor --libs` copies the SDK and the locked library archives into
`pinstant-sdk/` (archives in `pinstant-sdk/libs/`); `pin build` then needs no
network. Downloads are cached in `~/.pinstant/libs` (`PIN_HOME` moves it).

## Licences

`pin package` puts each library's licence files in `licenses/<library>/`
and a `licenses/CREDITS.txt` listing every library with its attribution.

- **GPL** libraries need a GPL game: `pin package` refuses a GPL library in a
  game whose `manifest.license` is not GPL (`pin build` warns).
- **LGPL** libraries are allowed with a warning. Because they are linked
  statically, the package gets `relink/`: your object files, the other
  libraries and the link command, so a user can relink with a modified
  version of the LGPL library, as the LGPL requires.
- The store only hosts libraries any game may link (no GPL); every wave 1
  library is MIT, Zlib or public domain.

### Codecs and patents

Media libraries in the registry: `openh264` (H.264 decoder, BSD-2-Clause), `opus`
(BSD-3-Clause), `speexdsp` (the resampler, BSD-3-Clause) and `pinmp4` (MP4 demuxer, MIT).
**AAC** is not a registry library. The console OS decodes it (faad2, GPL-2.0-or-later, inside
the OS) and your program calls it through `pin_aac.h`, the ABI rc10 `aac_*` entries, so your
program links no GPL code. `pinmp4` (1.1.0) gives each packet's edit-list trims, which apply
to `pin_aac_decode`'s output as they do to Opus.

Copyright licences are only half of it. **H.264 and AAC (and HE-AAC) are covered by pool
patents** (Via LA). Shipping a decoder, or an app that decodes these formats, can need a pool
licence in some countries:
- Cisco's openh264 royalty cover applies only to binaries Cisco itself distributes, not to the
  registry's build from source.
- **Opus** comes with royalty-free patent licences declared to the IETF.
- MP4 demuxing and resampling need no licence as far as known.

Pinstant has noted this and carries on (the console's licence audit, section 6). **As an app
developer you are responsible for your own app's codec use.** Where it matters, prefer Opus for
audio you encode yourself.

## Writing a library

```sh
pin lib new mylib            # lib.json, include/, src/, test/smoke.c, LICENSE
pin lib build                # compile it with the SDK
pin lib test                 # build tests.target into a program; it must link and pass pin check
pin lib package              # dist/mylib-0.1.0-r1.tar.zst (source + lib.json with files and sha256s)
pinpub lib publish dist/mylib-0.1.0-r1.tar.zst
```

`lib.json`:

| key | |
|---|---|
| `name`, `version`, `revision` | `version` is the upstream version (MAJOR.MINOR.PATCH); bump `revision` for a new port of the same upstream version |
| `description`, `homepage`, `upstream` | `upstream`: `{"url", "sha256"}` or `{"url", "commit"}` of the original source |
| `license`, `license_files`, `attribution` | SPDX expression, files to ship, one-line credit |
| `sdk` | SDK range, with a minimum: `">=1.0, <2.0"` |
| `abi_min_minor` | raises the game's `build.abi_min_minor` if the library needs newer kernel calls |
| `sources`, `exclude` | globs relative to the library folder (`exclude` filters `sources` only) |
| `include` | private include folders |
| `public_include`, `public_defines` | also used when compiling the game and dependent libraries |
| `defines`, `cflags`, `cxx_std` | for the library's own sources |
| `features` | `{"default": [...], "<name>": {"sources", "defines", "public_defines", "include", "cflags", "dependencies"}}` |
| `dependencies` | other libraries, like `pin.json` |
| `provides` | names whose symbols this library defines (two libraries providing the same one cannot be linked together) |
| `tests` | `{"target": [...], "host": [...], "features": [...]}`: the smoke program and host behaviour test |
| `package_exclude` | globs left out of the archive (`build/`, `dist/`, dot files are always left out) |

Versions are immutable once published. The owner can **yank** a version
(`pinpub lib yank mylib 0.1.0-r1`) so new resolutions skip it, or narrow its
SDK range (`pinpub lib sdk-cap mylib 0.1.0-r1 1.3`). Libraries from new
owners wait for an admin to approve the name.

The ports of the system store's libraries live in the `pinstant-libs` repo,
which builds, host-tests and link-tests each one in CI.
