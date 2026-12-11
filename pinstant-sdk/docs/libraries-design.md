# Libraries: a package system for the SDK (design)

Status: **implemented (first cut)** (🟨C, 2026-12-05): registry on the store
server, `pin` dependency commands + `pin.lock` (`tools/pinlib`), `pinpub lib`,
the `pinstant-libs` repo with CI and wave 1. User guide: `docs/libraries.md`.
The decisions are recorded at the end. Nothing here changes the kernel ABI.

Games need the same libraries again and again: decompression, image and
font loading, audio decoding and mixing, scripting, physics, JSON, TLS, and
a familiar API to port from (SDL2, more of OpenGL). Today each port copies
the code into its own tree and hand-writes the build lines in `pin.json`.
This design adds a cargo-like layer to `pin`: libraries are declared by
name and version, resolved, pinned in a lockfile, built, linked and
credited automatically.

## 1. The model

Every program is one **static-PIE AArch64 ELF**. There is no dynamic
loader, and there won't be one: the kernel loads one image, applies
`R_AARCH64_RELATIVE` relocations and jumps in. So a library is always
**linked statically** into the game, and the question is only what gets
distributed: source or a prebuilt archive.

| | Source package (pin builds it) | Prebuilt `.a` |
|---|---|---|
| Toolchain fit | Built with the game's clang, SDK headers (`runtime/libc`, `libm`, C++ subset) and target flags (`-mcpu=cortex-a72`, `-fPIE`, `-mstrict-align` where needed) | Must match the SDK it was built against: libc headers and struct layouts, `PIN_ABI` minor, compiler-rt/builtins, C++ subset. A mismatch fails at link time or, worse, at run time |
| SDK upgrades | Rebuilds automatically with the new SDK | A new binary per SDK version (a build matrix to host) |
| Options | Features become defines and source sets (`lua` with or without `os`/`io`, `miniaudio` decoders on or off), chosen per game | One fixed configuration, or a combinatorial set of binaries |
| Debugging and LTO | Full source, the game's `-O`/`-g`, cross-module inlining possible | Opaque; whatever flags the publisher chose |
| Licences | GPL/LGPL obligations (source, relinking) are met by construction | An LGPL `.a` in a static game still needs the object files for relinking; a GPL `.a` needs its exact source shipped |
| Trust | You build what you can read; the hash covers the source | The hash covers a binary nobody can audit |
| Build time | Compiles once per machine and configuration, then cached (section 2.5). Lua is about 2 s, Opus about 10 s on a dev PC | Zero |
| Closed-source libraries | Not possible | Possible, but only if the vendor builds for pinstant (see FMOD, section 5) |

**Recommendation: source packages.** The source is the truth. A prebuilt
`.a` is only a cache: CI may upload archives built for a given
`(library, revision, SDK version, clang major, feature set)` key, and `pin`
uses one only when the key matches exactly. Otherwise it builds from source.
Closed-source binary libraries are out of scope for v1 (section 5).

A library package is the upstream source, our port patches (applied and
stored as plain files, with the patch kept for reference), and a `lib.json`:

```json
{
  "name": "lua",
  "version": "5.4.6",
  "revision": 1,
  "description": "Lua 5.4 interpreter and C API (no os/io by default)",
  "license": "MIT",
  "license_files": ["LICENSE"],
  "attribution": "Lua 5.4, Copyright (C) 1994-2023 Lua.org, PUC-Rio",
  "homepage": "https://www.lua.org",
  "upstream": {"url": "https://www.lua.org/ftp/lua-5.4.6.tar.gz", "sha256": "7d5ea1b9..."},
  "lang": "c",
  "sdk": ">=1.0, <2.0",
  "abi_min_minor": 0,
  "sources": ["src/*.c"],
  "exclude": ["src/lua.c", "src/luac.c"],
  "include": ["src"],
  "public_include": ["include"],
  "defines": ["LUA_USE_C89"],
  "cflags": ["-Wno-unused"],
  "features": {
    "default": [],
    "os": {"defines": ["PIN_LUA_OS=1"], "sources": ["pin/loslib_pin.c"]}
  },
  "dependencies": {},
  "tests": {"host": "test/run_host.sh", "target": "test/smoke.c"}
}
```

- **`version` + `revision`.** `version` is the upstream version (semver,
  or the upstream scheme mapped to three numbers). `revision` counts our
  ports of that version: a fix to the port is `5.4.6` revision 2, not a
  fake `5.4.7`. Ranges match `version`, and the newest revision of the
  chosen version wins.
- **`sdk` and `abi_min_minor`.** The SDK range the port supports
  (`">=1.0, <2.0"`; section 1.1), and the oldest kernel ABI minor its calls
  need (most libraries call
  no ABI at all; a library that uses, for example, `net_*` or
  `audio_open` says so). The game's own `abi_min_minor` can't go below
  any dependency's.
- **Output.** `pin` compiles the package into `lib<name>.a` with the
  game's toolchain. Public headers are exposed as `-isystem` paths to the
  game and to the libraries that depend on it.

### 1.1 SDK compatibility

Every library version declares which SDK versions it supports, and every
built artefact records what it was built with.

- **Declared range (required).** `lib.json` `"sdk"` is a range with a
  minimum and an optional maximum, e.g. `">=1.0, <2.0"`. The registry
  refuses an upload without a minimum. With no maximum, the version is
  "until proven otherwise" (see the CI marking below).
- **Built-with record (automatic).** `pin lib package` writes
  `"built_with": {"sdk": "1.0.0", "abi": {"major": 1, "minor": 0}, "clang": "15.0.7",
  "target": "aarch64-none-elf", "cpu": "cortex-a72"}` into the archive's
  `lib.json`. That is the SDK the port was developed and tested against, so
  the lower end of `sdk` can't be above it.
  - **Prebuilt `.a`** (the cache, section 1) carry the full key in their
    metadata: SDK version, ABI major/minor, clang version, target and
    flags, and feature set. `pin` uses one only when every field matches
    the game's build. Anything else falls back to source.
- **Tested-compatible list (from CI).** For each library version, the
  registry keeps `"compat": {"1.0.0": "ok", "1.1.0": "ok", "1.2.0": "failed"}`,
  one entry per SDK release, filled by the CI compat run (section 6). The
  declared `sdk` range is the publisher's promise; `compat` is what was
  verified.
- **Resolver rules.**
  - The game's SDK version (pin.json `"sdk"`) must be inside the library's
    declared `sdk` range. If it isn't, that library version **is not a
    candidate**. If no version is left, it's an error naming the library,
    its range and the game's SDK.
  - Inside the range but with `compat` saying `failed` for the game's SDK:
    the version is skipped. If nothing else matches, it's an error with the
    CI log link.
  - Inside the range with no `compat` entry for that SDK yet (a brand-new
    SDK): allowed, with a **warning** ("lua 5.4.6-r2 is untested with SDK
    1.2.0").
  - The ABI: a library's `abi_min_minor` above the game's `abi_min_minor`
    raises the game's requirement, with a note. A library that needs a
    newer ABI *major* than the game's SDK is not a candidate.
- **`pin update`** picks the newest version (then revision) whose range
  includes the game's **pinned** SDK and whose `compat` isn't `failed`. It
  never moves the game to a new SDK. That's a separate, explicit step:
  `pin sdk upgrade` re-resolves against the new SDK and shows what
  changes.
- **The registry shows compatibility per version.**
  - On `GET /api/v1/libs/{name}` and on the web page: the declared range,
    the built-with record, and the `compat` matrix.
  - The newest SDK row is highlighted, so publishers can see a broken port
    at a glance.

**What happens when the SDK's libc or headers change.**

- **Source packages rebuild automatically.** The build cache key
  (section 2.5) includes the SDK version and a hash of the SDK's `include/`
  and `runtime/*/include/` trees. Any change to libc, libm, the C++ subset
  or `pin_abi.h` gives a new key, so every library is rebuilt from source
  on the next `pin build`. Nothing stale is linked.
- **Prebuilt `.a` are never reused across SDK versions.** They are only a
  cache for one exact key.
- **Compatibility is expected within an SDK major.** SDK minors add to libc
  and headers and don't change existing struct layouts (the versioning
  rules). So a library that built with 1.0 should build with 1.1, but CI
  checks rather than assumes (below).
- **A break shows up as a compile or link failure in CI.** The fix is a
  new revision of the port with its `sdk` range set accordingly. The old
  revision's range is capped at the last good SDK (the registry allows
  lowering a published version's *maximum* as metadata; the archive itself
  stays immutable).
- **CI rebuilds against every SDK release.** The compat workflow
  (section 6) runs on every SDK tag and builds and link-tests each
  library's newest revisions. For every version inside its declared range
  it records `ok` or `failed`. It **marks compatible automatically** (an
  `ok` entry, which needs no human). A failure only marks `failed` and
  notifies the owner: it never changes the declared range or publishes
  anything by itself.

## 2. The project file

### 2.1 Dependencies in `pin.json`

A top-level `dependencies` object. It sits beside `manifest` and `build`,
not inside `manifest`, so it never reaches the store's game manifest.

```json
{
  "sdk": "1.0.0",
  "manifest": { "...": "..." },
  "build": { "sources": ["src/*.c"], "libs": ["pgl"] },
  "dependencies": {
    "stb_vorbis": "1.22",
    "lua":        {"version": "~5.4", "features": ["os"]},
    "box2d":      "^3.0",
    "cjson":      {"version": "^1.7", "registry": "my-studio-store"},
    "mylib":      {"path": "../mylib"}
  }
}
```

- **Version requirements** use the cargo syntax: `"1.22"` means `^1.22`,
  plus `~`, `=`, `>=` / `<` pairs and `*`.
- **`features`** are additive. `default-features: false` turns the
  defaults off.
- **`path`** points at a local library (a directory with `lib.json`):
  for library authors and in-tree ports.
- **`registry`** names a registry from `pin registries` (section 3). The
  default is the system store.
- **Unchanged:** `build.libs` (`pgl`) stays for the SDK's own runtime
  libraries, which are versioned with the SDK, not through this system.

### 2.2 The lockfile: `pin.lock`

Written by `pin add`, `pin update` and the first `pin build`, and committed
with the game.

```json
{
  "lock_version": 1,
  "sdk": "1.0.0",
  "packages": [
    {"name": "lua", "version": "5.4.6", "revision": 1, "features": ["os"],
     "registry": {"store_id": "887cfe62-9518-4f05-8fc5-dc844b2ead5e", "url": "https://pinstant.ezmuze.co.uk"},
     "sha256": "3b1f...", "license": "MIT", "dependencies": []},
    {"name": "libpng", "version": "1.6.43", "revision": 2, "features": [],
     "registry": {"store_id": "887cfe62-...", "url": "https://pinstant.ezmuze.co.uk"},
     "sha256": "9a0c...", "license": "Libpng-2.0", "dependencies": ["zlib 1.3.1"]}
  ]
}
```

- **What gets checked.** `pin build` uses exactly the locked
  `(name, version, revision, sha256)` set. It checks the sha256 of every
  downloaded or cached source archive and stops if one differs.
- **Changing it.** Only `pin add`, `pin remove` and `pin update` rewrite
  the lock. `pin build --locked` (CI) fails instead of resolving when
  `pin.json` and `pin.lock` disagree.
- **Registry identity.** `registry` records the store's `store_id`
  (§7a), not only its URL, so a moved store is still recognised.

### 2.3 Commands

| Command | Does |
|---|---|
| `pin add lua@~5.4 [--features os] [--registry r] [--path dir]` | add or change a dependency, resolve, update `pin.lock`, fetch |
| `pin remove lua` | drop it; resolve again (unused transitive libraries go too) |
| `pin update [lua]` | re-resolve all (or one) to the newest matching versions and revisions; prints the changes |
| `pin build` | as today, plus: resolve if there's no lock, fetch, build the libraries (cached), link them, collect licences |
| `pin libs [--tree]` | list resolved libraries, versions, features and licences (`--tree` shows who pulls what) |
| `pin search <words>` / `pin info lua` | query the registry |
| `pin sdk upgrade [version]` | move the game to another SDK: re-resolve every library against it, show the changes, update `pin.json` `sdk` and `pin.lock` |
| `pin vendor [--libs]` | as today (copies the SDK); `--libs` also copies the locked library sources (2.4) |
| `pin lib new/build/test/package` | for library authors: scaffold `lib.json`, build it alone, run its tests, make the `.tar.zst` |
| `pinpub lib publish/yank/unyank/owners` | the registry side (section 3) |

### 2.4 Resolution and conflicts

C has one global symbol namespace, so **a game links exactly one version
of each library**. Cargo can link `rand 0.7` and `rand 0.8` side by side;
we can't, because `inflate` would be defined twice. Resolution is
therefore simpler and stricter than cargo's:

1. Collect every requirement on each library, from the game and,
   transitively, from libraries (libpng needs `zlib ^1.2`).
2. Intersect them. Drop versions whose `sdk` range excludes the game's
   SDK, or whose CI `compat` says `failed` for it (section 1.1). Pick the
   **highest version** left, then its highest revision. Yanked versions are skipped unless already locked.
3. An empty intersection is an error, with the chain spelled out:
   `zlib: game wants ^1.3 (pin.json), libpng 1.6.43 wants ~1.2.13 → no
   version satisfies both`. Fixes: relax a requirement, `pin update`
   libpng, or pin an override.
4. **Features unify** across the graph (the union, as in cargo).
5. **Overrides.** `"overrides": {"zlib": {"path": "../zlib-fixed"}}` in
   `pin.json` replaces a library everywhere in the graph, for local
   patches. The lock records `source: "override"`.
6. **Duplicate symbols across different libraries** (two libraries each
   bundling `stb_image`) are caught at link time. `lib.json` can declare
   `"provides": ["stb_image"]`, and resolution refuses two providers of the
   same thing, with a clear message, before the linker does.

Link order is topological, and libraries go inside the existing
`--start-group ... --end-group` with libpgl, libpin, libc and libm, so
order mistakes can't cause unresolved symbols.

### 2.5 Building and caching

- **Where it builds.** `build/deps/<name>-<version>-r<rev>/` in the project.
  The build is keyed by `sha256(source) + SDK version + clang major + target
  flags + features`.
- **SDK header hash.** The key also includes a hash of the SDK's headers
  (section 1.1), so any libc or header change forces a rebuild.
- **Shared cache.** A per-user cache, `~/.pinstant/libcache/<key>/lib<name>.a`,
  lets several games share one build. CI keeps the cache on its scratch
  dataset (section 6).
- **Isolated flags.** A library is built with the SDK's base flags plus its
  own `lib.json` flags, never the game's `cflags`. So a game's `-w` or
  `-DNDEBUG` doesn't silently change a library. A game can pass flags on
  purpose with `"dependencies": {"lua": {"cflags": [...]}}`, and that changes
  the cache key.
- **Downloads** come from the registry over HTTP(S) and are checked
  against the lock's sha256. An offline build works if everything is in
  the cache or vendored.

### 2.6 Fit with `pin vendor`: reproducible games

- **`pin vendor --libs`** copies each locked library's exact source into
  `pinstant-sdk/libs/<name>-<version>-r<rev>/`, next to the vendored SDK.
  It records `"source": "vendor"` in `pin.lock`, keeping the sha256.
- **A vendored game builds offline forever.** It has its own copies of the
  SDK and every library, pinned by hash, so a registry going away or a
  version being yanked doesn't affect it.
- **Archived ports** (Quake, Doom, SameBoy) can stay fully vendored.
  `pin build` prefers vendored sources whenever the lock says so.
- **Store packages:** a game package doesn't contain library sources. It
  contains their licences and attributions (section 4), and the game's
  source link covers the rest.

### 2.7 Rust games

- **Rust code stays with cargo.** `no_std` + `alloc` crates already work
  through Cargo (`docs/rust.md`). `pin` doesn't manage Rust crates and
  doesn't replace crates.io: `Cargo.toml` and `Cargo.lock` are the source
  of truth for Rust code.
- **A Rust game can use a pin library** (Lua, Box2D, Opus):
  - It lists the library in `pin.json` `dependencies`, as a C game would.
    `pin build` builds `liblua.a` and links it next to the crate's
    staticlib.
  - Before running cargo, `pin` exports `PIN_DEP_<NAME>_INCLUDE` and
    `PIN_DEPS_INCLUDE` (all public include dirs) and `PIN_DEPS_CFLAGS`, so a
    `-sys` crate's `build.rs` can run `bindgen`, or just declare
    `extern "C"`.
  - The crate must not also build the C library itself, so a `-sys` crate
    should support a "system/prebuilt" mode (most do, via an env var or
    feature).
- **Later:** a `pinstant-libs` set of tiny `-sys` crates (`pinstant-lua-sys`,
  `pinstant-box2d-sys`) as path dependencies in the SDK `rust/` directory,
  generated from the same `lib.json`.

## 3. The registry

### 3.1 Where it lives

| | Store server (recommended) | Git index on Forgejo |
|---|---|---|
| Already has | accounts, API tokens, `pinpub`, sha256 on every file, `.tar.zst` handling, admin approval, multi-store identity (§7a: `store_id`), LAN deploy and backups | git hosting, PR review |
| Publishing | `pinpub lib publish` (one HTTP upload, the server validates `lib.json`) | a PR to the index repo + a release asset on the library repo |
| Third parties | anyone who runs a store can run a library registry; `pin registries add <url>` | needs access to our Forgejo (private, LAN only today) |
| Offline/mirror | `pin` caches downloads; a store can mirror another's libraries later | clone the index |
| Work | new endpoints + tables (smaller than engines or systems were) | index format, CI to build release archives, auth for private Forgejo |

**Recommendation: the store server**, with the same multi-store model as
games (§7a):
- **Registries in `pin`.** `pin registries` lists them. The default is the
  system store; others can be added by URL.
- **Pinned by identity.** Each registry is pinned by its `store_id`.
- **Resolution order.** Requirements resolve in the named registry, or the
  default when none is named. There is no silent fallback across
  registries, so a library can't be replaced by another store's library
  with the same name.

Libraries are **not games**: they never appear in console listings, the
web store's game pages or `/api/v1/games`. They get their own section on
the web UI ("Libraries": name, versions, licence, readme, which games use
it).

### 3.2 API (sketch)

| Request | |
|---|---|
| `GET /api/v1/libs?q=` | search |
| `GET /api/v1/libs/{name}` | metadata + every version: `{version, revision, sdk, built_with, compat, license, features, dependencies, sha256, size, url, yanked, published}`; this is also the resolver's index (one request per library, like cargo's sparse index) |
| `GET /files/libs/{name}/{name}-{version}-r{rev}.tar.zst` | the source archive (immutable) |
| `GET /files/libs/{name}/prebuilt/{key}.a` | optional CI-built archives (section 1); listed under the version |
| `POST /api/v1/publish/libs/{name}/versions` | `pinpub lib publish`: upload; validates `lib.json`, licence fields, paths, size; versions and revisions can't be reused (409) |
| `POST /api/v1/publish/libs/{name}/versions/{v}/{rev}/yank` `{"yanked": true\|false}` | owners |
| `POST /api/v1/publish/libs/{name}/owners` | add or remove owners (users or creators, as for games) |
| `POST /api/v1/publish/libs/{name}/versions/{v}/{rev}/sdk` `{"max": "1.2"}` | owners: cap a published version's SDK range (metadata only; the archive is immutable) |
| `POST /api/v1/admin/libs/{name}/versions/{v}/{rev}/compat` | CI: record a tested SDK result (section 1.1) |

### 3.3 Rules

- **Names.** Library names are `[a-z0-9_-]`, global per registry, and
  first come, first served. Ports of well-known libraries use the upstream
  name. Registry admins can reserve and transfer names.
- **Immutable.** A published `(name, version, revision)` never changes.
  The archive's sha256 is fixed at upload and recorded in every lockfile
  that uses it.
- **Yanking** hides a version from new resolution. Locked games keep
  building with it, and `pin build` prints a warning. Admins can also
  **remove** an archive for legal reasons, in which case vendored copies
  are the fallback.
- **Approval.** A new library name needs admin approval, the same flow
  as a creator's first game. New versions of an approved library go live
  immediately.
- **Checksums** are sha256, over the archive and over each file listed
  in the archive's `files` index (the same format as game packages).
  Signing can follow the store's planned ed25519 key (`signing_key` in
  the store identity).

## 4. Licences

Licence metadata is **mandatory**.
- **`lib.json` fields.** `license` is an SPDX expression, such as `MIT`,
  `Zlib`, `BSD-3-Clause`, `Apache-2.0 OR GPL-2.0-or-later` or
  `Libpng-2.0`. `license_files` lists at least one file. `attribution` is
  the one-line credit.
- **Rejected uploads.** The registry refuses a library without these
  fields, or one whose SPDX id isn't on the allowed list. `LicenseRef-*`
  needs admin approval.

`pin build` and `pin package` do the rest:
- **Collect.** They copy every linked library's `license_files` into the
  package as `licenses/<name>/...`, next to the existing
  `licenses/pinstant-sdk.txt`, and write `licenses/CREDITS.txt`: one line
  per library (name, version, attribution, licence).
- **Check compatibility** between the game's `manifest.license` and every
  dependency:

  | Dependency licence | Game licence not GPL-compatible | Result |
  |---|---|---|
  | permissive (MIT, BSD, Zlib, ISC, Libpng, Apache-2.0, public domain) | any | OK; attribution collected |
  | `GPL-*` | proprietary or GPL-incompatible | **error**: "lua-foo is GPL-3.0; a game that links it must be GPL-3.0-compatible". `pin build --allow-license GPL-3.0` turns it into a warning for private builds, but `pin package` still refuses |
  | `LGPL-*` | anything not GPL/LGPL | **warning**: a statically linked LGPL library requires users to be able to relink; ship object files or avoid it. Off the first list for that reason |
  | `GPL-2.0-only` with `Apache-2.0` | | warned (incompatible) |
  | dual (`A OR B`) | | the first acceptable branch is used; the choice is shown in `pin libs` and the credits |

- **Other games.** A game with no `manifest.license` is treated as
  proprietary for this check. The store shows the collected credits on the
  game page (from `licenses/CREDITS.txt`).

## 5. The first libraries

Porting effort (rough):
- **S** is under a day: it builds with SDK flags plus a tiny shim.
- **M** is a few days: it needs libc or libm gaps filled, a platform layer,
  or turning threads off.
- **L** is a week or more.

### Porting prerequisites

These limits shape every port:
- No threads.
- A freestanding libc with a growing coverage. libm still lacks `expf`
  and `fmodf`, for example (🟫G's report); 🟧E is filling the gaps.
- A C++ subset with no exceptions or RTTI, and no STL containers yet.
- No hardware random-number source in the ABI.

| Library | Licence | Use | Effort | Notes |
|---|---|---|---|---|
| **zlib** 1.3.x | Zlib | deflate/inflate, gzip | S | plain C89, no OS calls needed if `gz*` file functions are left out (or mapped onto `stdio`, which libc has). Needed by libpng |
| **miniz** 3.x | MIT | single-file deflate/inflate + zip reading | S | smaller alternative to zlib with zip archive support; recommend shipping both (zlib for libpng and compatibility, miniz for zip asset packs) |
| **stb_image** 2.x | MIT / public domain | PNG, JPEG, TGA, BMP, PSD, GIF, HDR loading | S | already in the SDK's libpinshell (PNG + JPEG); publish as a library with all decoders as features |
| **libpng** 1.6.x | Libpng-2.0 | full PNG (all chunks, writing) | S/M | needs zlib; disable `setjmp`-free mode issues (libc has `setjmp`); turn off NEON intrinsics first, then enable |
| **stb_truetype** 1.x | MIT / public domain | TrueType rasterising, font atlases | S | float maths; needs libm `sqrtf`, `floorf`, `ceilf`, `cosf`, `acosf`, `fabsf` (check coverage) |
| **stb_vorbis** 1.22 | MIT / public domain | Ogg Vorbis decoding | S | single file; push or pull API; the quick win for music |
| **libogg + libvorbis** 1.3.x | BSD-3-Clause | reference Vorbis (encoder too) | M | only if stb_vorbis proves too slow or lacking; float, larger |
| **Opus** 1.5 (+ **opusfile**, + libogg) | BSD-3-Clause | low-latency voice/music codec | M | build with `NONTHREADSAFE_PSEUDOSTACK` or `VAR_ARRAYS` (no `alloca` in libc), `FIXED_POINT` off, NEON on (`OPUS_ARM_MAY_HAVE_NEON_INTR`); opusfile needs a file-callback shim |
| **Lua** 5.4.6 | MIT | game scripting | S/M | needs `localeconv`/`strtod`/`snprintf` coverage, `time`/`clock` (map to `pin_time`); `os`/`io` libraries as features over the save-folder file API |
| **Box2D** 3.x | MIT | 2D physics | S/M | C17; its task system has a single-thread default; SIMD via NEON (or scalar fallback); needs libm float functions |
| **Chipmunk2D** 7.x | MIT | 2D physics (alternative) | S | plain C99; smaller and older than Box2D v3 |
| **3D physics: Bullet** 2.x / **ReactPhysics3D** / **Jolt** | Zlib / Zlib / MIT | rigid bodies, collision | Bullet **L**, Jolt **L+** | Bullet uses its own containers (`btAlignedObjectArray`), so it fits the C++ subset best, but needs `new`/`delete` alignment and no RTTI/exceptions. Jolt and ReactPhysics3D need the STL. Recommend Bullet once the C++ subset has `<vector>`-free builds verified, or a later "full C++ runtime" step |
| **cJSON** 1.7.x | MIT | JSON read/write (DOM) | S | plain C89. The SDK's own JSON tokenizer (libpinsys) stays for small parsers; **jsmn** (MIT, S) as a zero-allocation alternative |
| **mbedTLS** 3.6 LTS | Apache-2.0 OR GPL-2.0-or-later | TLS 1.2/1.3 over `net_tcp_*` | M/L | **Done, in the SDK runtime** (not the registry): `"libs": ["pinhttp"]`, `<pinstant/pin_http.h>`, mbedTLS 3.6.8 seeded from `sys_random`, dates from `time_utc`, Mozilla roots built in. See [https.md](https.md) for why it is not a registry library |
| **SDL2-compatibility layer** ("pinsdl") | Zlib (own code, SDL-style) | porting existing SDL2 games | L | own implementation of the SDL2 API subset games use most: `SDL_Init`, events from `pin_input` (keyboard, pads as `SDL_GameController`), `SDL_GetTicks`/`SDL_Delay`, surfaces and `SDL_Renderer` over `pin_fb` or pgl, `SDL_GL_*` over pgl, audio via `audio_open`/`audio_write` with the callback pumped from `SDL_PumpEvents` (no threads), `SDL_RWops` over libc files. Not the real SDL (whose platform layers assume an OS). **Owner to agree: 🟧E (SDK) with 🟦A for input/audio semantics** |
| **Fuller GL on pgl** | MIT (part of pgl) | more OpenGL 1.x for ports | M/L | pgl is a GL 1.1 subset over V3D with precompiled shader variants. The candidates are fixed-function features ports hit (fog, more `glTexEnv` modes, display lists, `glDrawElements` variants, alpha test, client arrays, `GL_LINES` widths), plus a **GLU/`gluBuild2DMipmaps`** library. A shader-based GLES2 layer needs an offline (build-time) V3D shader compiler from Mesa, which is a separate, larger project. **Owner to agree: pgl's owner (🟦A/🟧E)**; it may belong in the SDK runtime rather than in this registry |
| **miniaudio** 0.11 | MIT-0 or public domain | decoding (WAV, FLAC, MP3) + a mixing/effects engine | M | build with `MA_NO_DEVICE_IO`, `MA_NO_THREADING`; drive `ma_engine_read_pcm_frames()` each frame into `audio_write`. Recommended default mixer |
| **SoLoud** 2020 | Zlib | game audio engine (buses, filters, 3D audio, speech, tracker music) | M | C++ without STL; use the null backend + `mix()` into `audio_write`; threads off. The richer FMOD-like option |
| **libxmp-lite** | MIT | MOD/XM/S3M/IT music | S | popular in ports (tracker music) |
| **dr_wav / dr_flac / dr_mp3** | MIT-0 or public domain | standalone decoders | S | also inside miniaudio; publish separately for games without a mixer |

**FMOD.** FMOD Engine and FMOD Studio are proprietary. They ship only as
prebuilt libraries for real OSes (Windows, macOS, Linux/glibc, Android,
iOS, consoles under NDA) and depend on those OSes' threads, files and
audio devices. They can't be linked into a bare-metal static-PIE pinstant
program, and their licence doesn't allow redistributing or modifying them
for a new platform. Firelight would have to port it themselves. So FMOD
is not possible here. The open alternatives:
- **miniaudio** for most games.
- **SoLoud**, for FMOD-like buses, filters and 3D sound.
- **libxmp-lite** for music.

FMOD Studio's event and authoring workflow has no direct open equivalent.
SoLoud's buses and filters plus a small event table in the game cover the
usual cases.

**Suggested order:**
1. **Wave 1:**
   - zlib, miniz, stb_image, stb_truetype, stb_vorbis, cJSON, Lua.
   - All small, and they prove the tooling.
2. **Wave 2:**
   - miniaudio, Box2D, libpng, Opus + opusfile, libxmp-lite.
3. **Wave 3:**
   - pinsdl, the GL additions, mbedTLS (once there's an entropy call), Bullet.

## 6. CI

- **One repo.** A `madninjaskillz/pinstant-libs` repo holds one directory
  per library: `lib.json`, `pin/` shims, `patches/`, tests, and a
  `fetch.py` that downloads the upstream tarball and checks its sha256.
- **The upstream source is committed** after fetching. Builds then never
  need the network, and the archive `pinpub lib publish` uploads is exactly
  what was reviewed.
- **Every push** to the libs repo runs on the `pinstant` runner (clang 15,
  the SDK checked out at its `main`):
  - `pin lib build` for each library and each feature set in its test
    matrix.
  - **Host tests:** the library's own test suite built for x86-64 with
    gcc or clang where upstream has one (zlib `example`, Lua's test suite
    subset, Box2D's unit tests, Opus test vectors). This checks the patched
    source is still correct.
  - **Target link test:** a tiny test game per library, `test/smoke.c`,
    built with `pin build`. It must link and pass `pin check`, the static
    PIE and ABI checks. Running on hardware is left to the remote tools
    (`pinctl`) on the dev console, by hand at first.
  - **Licence lint:** SPDX ids, licence files present, and the
    `pin libs`-style compatibility table for the test games.
- **Publishing.** A tag such as `lua-5.4.6-r2` publishes that library
  with `pinpub lib publish`. It uses a store API token stored as a Forgejo
  Actions secret, which the user adds.
- **Rebuilding against new SDKs.** Source packages rebuild themselves, so
  a new SDK needs no republishing, only checking:
  - **On an SDK tag** (`sdk-vX.Y.Z`, or each SDK `main` push, nightly),
    the SDK repo starts the libs repo's `compat` workflow with the new SDK.
    It builds and link-tests every library's newest revision and posts a
    matrix (library × SDK → OK, failed) as the run summary. It also writes
    each result to the registry's `compat` field through an admin API
    (`POST /api/v1/admin/libs/{name}/versions/{v}/{rev}/compat`
    `{"sdk": "1.2.0", "result": "ok"|"failed", "log": url}`), so a
    compatible library is marked automatically (section 1.1).
  - **When something breaks**, the port gets a new revision, with its
    `sdk` range adjusted. Old revisions keep their old `sdk` range, so the
    resolver never picks them for the new SDK.
  - **Prebuilt cache** (optional): the same workflow uploads the `.a`
    files for the newest SDK under the cache key, so `pin build` on a dev
    PC usually only downloads them.
- **Game repos** (console and SDK samples) add `pin build --locked` to
  their CI once they use dependencies, so an unreviewed lockfile change
  fails.

## 7. Work breakdown (once the questions are settled)

1. **🟨C, server:** `libs` tables and the API in section 3, a `pinpub lib`
   subcommand, and a web "Libraries" section.
2. **🟧E, `pin`:** `lib.json` validation, the resolver and lockfile, `pin
   add/remove/update/libs/search/info`, building and caching, the licence
   check and credits, and `pin vendor --libs`.
3. **libs repo and CI (🟨C with 🟧E):** porting libraries, wave 1 first.
4. **Owners agree:** pinsdl (🟧E/🟦A), the GL additions (pgl's owner), and
   the `random_bytes` ABI call (🟧E/🟦A) for mbedTLS.

## Decisions (user, 2026-12-05)

1. **Registry:** on the store server (`/api/v1/libs`, `/libs` on the web).
2. **Source only.** Archives carry source; CI-built archives are only a
   cache. No closed-source `.a` libraries.
3. **GPL in a non-GPL game:** a hard error for `pin package` (`pin build`
   warns).
4. **LGPL:** allowed, with a warning; `pin package` adds `relink/` (the
   game's object files, its other libraries and the link command) so users
   can relink a modified library.
5. **Wave 1 first** (zlib, miniz, stb_image, stb_truetype, stb_vorbis, cJSON,
   Lua); SDL2 later.
6. **Only the system store hosts libraries** for now.
7. **Untested SDK:** warn and allow.

## Implementation notes

- `tools/pinlib/pinlib.py` (driven by `pin.py`), `tools/pinlib/semver.py`
  (identical to the server's `app/semver.py`).
- Builds are cached in `~/.pinstant/libs/build/<name>-<ver>-r<rev>-<key>`;
  the key hashes the archive sha256, features, SDK version, SDK header
  contents, clang version, target and per-dependency `cflags`. Path libraries
  build in the game's `build/deps/<name>`.
- `lib.json` has `public_defines` (added to the game's compile too, e.g.
  `STBI_NO_STDIO`) besides the fields in §2; `exclude` filters only the base
  `sources`, not feature sources.
- SDK 1.0 libc/libm gaps (`ldexp`, `frexp`, `expf`, `fmodf`, `strerror`,
  `strspn`, `strpbrk`, `strcoll`, `iscntrl`/`isgraph`/`ispunct`, `freopen`,
  `setvbuf`, `struct tm`/`mktime`/`gmtime`/`strftime`, `<locale.h>`,
  `<signal.h>` `sig_atomic_t`, `BUFSIZ`, ...) are bridged in the libs repo by
  weak stand-ins (`compat/`), host-tested against glibc. They move into the
  SDK libc (🟧E); the next revision of each port then drops them.
