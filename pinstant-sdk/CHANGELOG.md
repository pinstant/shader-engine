# Changelog

All notable changes to the Pinstant SDK, newest first, in the style of
[Keep a Changelog](https://keepachangelog.com/en/1.1.0/). The SDK uses
[Semantic Versioning](https://semver.org/); the kernel ABI has its own
version (`PIN_ABI_MAJOR`.`PIN_ABI_MINOR` in `pin_abi.h`). Every release says
which ABI it targets and the oldest kernel ABI its programs need. Releases
are git tags `sdk-vX.Y.Z` (annotated). Rules: [docs/versioning.md](docs/versioning.md).

## [Unreleased] - 1.0.0

**Targets ABI 1.0 · needs kernel ABI 1.0.** First release, tagged
`sdk-v1.0.0` when ABI v1 freezes (Quake running as a package on hardware).
Until then the ABI is a draft (now **1.0-rc16**) and everything in flight
(gamepads, audio, net, engines and the overlay tab, shells) goes into 1.0.

### Changed (rc17: live view, store bridges, pgl effects, shader tools; no ABI table change)

- **The SDK is `1.0.0-rc17`.** rc17 is the SDK that carries the sections
  below down to "rc16": the `PLV1` live view side table, store bridges
  (`libpinbridge`, `libpinlua`, `"type": "bridge"` packages), the pgl
  effects API (`<pgl/pgl_fx.h>`) with the viewport fix, and the shader
  screensaver tools. **No v1 slot changes:** the ABI table is still 151
  entries (1224 bytes), no entry was added, removed or changed, no struct
  changed size, and `PIN_ABI_MINOR` is still 0.
- The rc17 snapshot (`tools/abi-check/abi-1.0-rc17.json`) differs from the
  rc16 one only by added constants: the suspend-entry flag bits and the
  reserved events 43..45 and `PIN_BG_*`.
- `pin new` now writes `"sdk_min": "1.0.0-rc17"`. As with rc16, an installed
  project that moves to rc17 is only updated on a console whose dashboard was
  built with SDK rc17 or later (dashboard v28); a first install and a shell
  package are not checked. Existing projects keep the minimum in their
  `pin.json`.
- **Validated on a Pi 400 (2026-12-10, kernel and dashboard v28 of the same
  day):** the live view (a held game's frame on the dashboard, its still
  after a restart, resume from memory and from the card), the shader engine
  with a shader as the screen saver, the smoke ring and glass in the
  dashboard, `samples/fillcost`. **Not yet run on a console:** installing a
  game through a store bridge (the folder bridge was installed by hand and
  the dashboard opened it; the store screens were not looked at), the
  Homebrew Hub bridge, the live view's `audio` call.

### Added (store bridges, Phase 1: on the console, not yet run on hardware)

- **`bridge://<package id>` stores.** libpinsys' HTTP client takes one
  registered extra scheme (`http_set_scheme`); libpinshell registers
  `bridge` and answers it with the bridge host (`shell_bridge.c`). Other
  programs get "bad URL".
- **`"type": "bridge"` packages** in pinpkg, `pin check`, `pin package` and
  the new `pin bridge package`: a script, a manifest and art, no program.
  Installing one adds its store entry; uninstalling removes the entry and
  the bridge's cache.
- The installer accepts from a bridge only engine-run data whose id carries
  the bridge's prefix (`PINSYS_INSTALL_FROM_STORE`).
- Store screens load every page of a list; installs from a bridge ask for
  `?prepare=1`; bridges are checked for updates every 24 hours with
  back-off.
- **Privacy:** a store is told only about games whose origin is that store
  (the hello list and the installed-game look-ups).
- **A shell now links `pinbridge` and `pinlua`** (`pin` adds them for
  `pinshell`): about 360 KB more in the dashboard's ELF.
- **Bridged games update by themselves**: the idle updater asks a bridge
  to prepare only a newer version (`?prepare=newer&from=N`); the bridge
  host answers with the versions, plan fields and manifest origin the
  updater checks. Engine-run data whose origin is a bridge passes the updater's
  SDK-minimum rule (it calls no ABI).
- **Categories follow the store browsed**
  (`pin_shell_store_category_count` / `_category`): a bridge's sections
  inside that bridge, every store's with all stores shown.
- **A bridge's file work is one small step per poll** (open, create, close,
  rename and remove each get their own; the cache index is read a little at
  a time and kept in memory). `pin_bridge_poll_max_what` and
  `pin_bridge_op_max_us` say which step was the longest.
- Host test fixes: `tests/host/build.sh` and `run_https_tests.build` now
  supply `pin_time_us` (the pinsys and pinshell host tests did not link);
  the host shell ABI gained `app_suspend_list` and `fs_info`; the
  automatic-update unit tests (`tests/host/auto_updates`, Linux only) link
  again, with the updater still reading a game's origin record exactly
  twice per update (it now tells the installer the origin it read).
- Tests: `tests/host/run_shell_bridge_tests.py`.
- No ABI change, no `pin_shell.h` change.

### Added (store bridges, Phase 0: PC only, nothing on a console changes)

- **`libpinlua`: a shared, sandboxed Lua 5.4.9 runtime** (`"libs": ["pinlua"]`,
  [docs/lua-runtime.md](docs/lua-runtime.md)). One interpreter build; each
  program that hosts scripts passes its own capability set and limits.
  Memory cap, sliced run time, instruction and pattern-step budgets, text
  source only, no io / os / debug / package. Lua is vendored from lua.org
  with one recorded 6-line patch (`runtime/libpinlua/NOTICE.md`).
- **`libpinbridge`: the store-bridge host** (`"libs": ["pinbridge"]`,
  [docs/store-bridge.md](docs/store-bridge.md)). Runs a bridge script and
  answers store requests through an interface shaped like `http.h`. Builds
  packages from a fixed manifest template (engine-run data only).
- Two bridges: `apps/bridges/folder` and `apps/bridges/homebrew-hub`.
- `pin bridge new / check / test / request / serve` (Python `pin`).
- Tests: `tests/host/run_pinlua_tests.py`, `tests/host/run_bridge_tests.py`,
  `tests/fuzz/run_fuzz.py`.
- No ABI change.

### Added (live view for shells; no ABI table change)

- **`<pinstant/pin_live_view.h>`: the `PLV1` side table** (`get_abi`, shells
  only, NULL on a console without it). `still_info` / `still_read` return the
  last frame of a suspended game (960x540 XRGB, kept beside its snapshot);
  `info` / `place` show the picture of the game frozen in memory in a
  rectangle of the screen, under or over the shell's planes; `audio` sets how
  the game is heard. `focus` and `checkpoint` are reserved. See
  [docs/live-view.md](docs/live-view.md).
- `pin_abi.h`: `PIN_SUSPEND_F_SAVES_CHANGED` and `PIN_SUSPEND_F_STILL` name the
  bits of `pin_suspend_entry._reserved[0]`; events `PIN_EV_BACKGROUNDED` (43),
  `PIN_EV_FOREGROUNDED` (44), `PIN_EV_VIEW_CHANGED` (45) and `PIN_BG_*` are
  reserved for a game running under the dashboard. No console sends them yet.
- pgl: `pgl_plane_alpha` commits the frame plane with per-pixel alpha
  (`PGL_HAS_PLANE_ALPHA`).
- Host test: `bash tests/host/run_live_view_test.sh`.
- Not tested on a console yet.

### Added (shader screensavers; no ABI change)

- **`pin shader new / check / package / bundle`** (`tools/pinshader`, and natively in
  `rust/pin-cli`): packs a Shadertoy-style GLSL shader as a data-only screensaver package
  (`"type": "app"`, `"category": "Screen savers"`, `"requires": {"format": "shadertoy"}`) run by
  the shader engine. Mandatory licence block, SPIR-V compiled and validated at packaging time.
  Needs `glslangValidator` and `spirv-val`. See `docs/shader-savers.md`.
- `pinpkg`: an `app` may be engine-run (`requires` / `content`) when it is a screensaver; new
  optional `license_terms`; a non-commercial licence (`-NC`) can never carry a price.
- Save sync never uploads a top-level `.cache/` folder of a save folder
  (`docs/files-and-saves.md`): for derived data such as a driver's pipeline cache.
### Added (pgl effects; no ABI table change)

- **`<pgl/pgl_fx.h>` (`PGL_FX_API` 1): offline-compiled fragment programs for
  pgl** (smoke ring, glass, two blur steps), blurred backdrops and half-size
  layers rendered off screen, quality levels High / Medium / Simple, and a
  switch that turns effects off after a failed GPU job or allocation.
  Additive to libpgl: no existing function, struct or behaviour changes, and
  a program that never calls `pgl_fx_*` submits byte-identical GPU jobs
  (host test). **No v1 slot changes** and no kernel change: the ABI table is
  still 151 entries (1224 bytes). `VERSION` stays rc16; libpgl is statically
  linked, so only programs rebuilt with this SDK get the new calls.
  On a Pi only `samples/fillcost` has run (2026-12-10, figures in the guide);
  a GPU fault still restarts the console and cannot be caught by pgl. [docs/graphics-pgl.md](docs/graphics-pgl.md).
- `PGL_FX_MEDIUM`: the off-screen passes take turns between even and odd
  frames, so the worst frame carries half of them. `pgl_fx_portal_ring`
  fades the smoke out over the outer 40% of its margin, so a short margin
  (fewer pixels) cuts nothing off.
- `PGL_FX_IF_SAME` for `pgl_fx_backdrop`: pgl keeps a slot's copy while the
  draws before the call, the clear colour and the textures are unchanged
  (a hash of the frame's draws), so a still screen pays for its blurred
  copies once. Opt-in per call; nothing runs for programs that do not pass it.
- `tools/shaders/fx`: GLSL, capture tool, Mesa dump and generator for
  `runtime/v3d/pgl_fx_shaders.h` (Mesa `2e34725b845a`, as `pgl_shaders.h`).
- `<pgl/pgl_fx_ref.h>`: the programs in C for software back-ends and host
  previews, tested against the GLSL.
- `samples/fillcost`: measures GPU time per megapixel for each program and
  per extra job on a console.
- Tests: `tests/host/run_pgl_fx_tests.py`, `tests/tools/test_pgl_fx.py`.

### Changed (rc16: Vulkan; no ABI table change)

- **The SDK is `1.0.0-rc16`.** rc16 adds Vulkan (below).
  **No v1 slot changes:** the ABI table is still 151 entries (1224 bytes),
  no entry was added, removed or changed, no struct changed size, and
  `PIN_ABI_MINOR` is still 0. This commit changes no ABI declaration.
- The rc16 snapshot (`tools/abi-check/abi-1.0-rc16.json`) differs from the
  rc15 one only by what the header gained after that snapshot was taken, all
  of it additive: `PIN_V3D_PARAM_SUPPORTS_BIN_OVERLAP` (0x1003),
  `PIN_V3D_PARAM_SUPPORTS_CHAINED_BCL` (0x1004),
  `PIN_V3D_SUBMIT_CL_FLUSH_CACHE` and `PIN_V3D_SUBMIT_CL_BIN_INDEPENDENT`,
  `PIN_COMMIT_NOWAIT` and `PIN_COMMIT_POLL`, `PIN_PLANE_SAND_CODED_ROWS`,
  `pin_display_info.commit_flags` (one of its reserved words; the struct is
  still 72 bytes), and `PIN_PAD_SLOTS` 4 to 8.
- **Consoles need a dashboard built with SDK rc16 to update to rc16
  packages.** `pin new` writes `"sdk_min": "1.0.0-rc16"`. A dashboard
  compares `sdk_min` with the SDK it was built with when it updates an
  installed game, app or engine: automatic updates skip a newer-`sdk_min`
  version and a sideloaded update is refused. A first install is not
  checked against `sdk_min`. Rebuild and install the dashboard (and any
  other program that updates packages through `libpinsys` or `libpinshell`)
  with this SDK. The kernel needs no change: it checks the ABI table size,
  not the SDK version.
- Existing projects are not affected: they keep the `sdk_min` in their
  `pin.json` (the SDK's own samples stay at rc15), and their packages still
  install on rc15 consoles. To make a new project installable on an rc15
  console, set its `sdk_min` to `1.0.0-rc15` by hand; it must not use
  Vulkan.

### Changed (Vulkan is no longer a preview; still rc16)

- **Vulkan left preview on 2026-12-09, inside rc16** (rc16 is unreleased, so
  `VERSION` does not change; see docs/versioning.md, "Previews").
  [docs/vulkan.md](docs/vulkan.md) says what "supported" covers and lists the
  known limits. In short: Pi 4 / 400 only, an OS with the Vulkan GPU
  interface is still required and the release OS does not have it yet, and
  the conditions first written for leaving preview (release-OS merge, a
  written submit-interface promise, a security review of the kernel's submit
  checker) were not met: the owner decided to go ahead.
- **Driver `0.1.0`**: the same bytes as `0.1.0-preview.2` (SHA-256
  `996d8b9f...ee81`), relabelled in `prebuilt/pinvulkan/provenance.json`. No
  rebuild, so its start-up refusal messages still say "Vulkan (preview)"
  until the next driver build. A package built now records
  `"vulkan_driver": {"version": "0.1.0", ...}`.
- **Packages are no longer marked.** `pin package` does not add
  `"preview": ["vulkan"]`, and drops it from a `pin.json` that lists it.
  `pin publish` and `pinpub publish` (Python and native) no longer refuse
  Vulkan projects or packages, including packages built while Vulkan was a
  preview.
- **The preview mechanism stays** for future features: a non-empty manifest
  `preview` list (declared in `pin.json`, or added by `pin` for a library
  named in its `PREVIEW_LIBS` table, which is empty now) is still refused by
  `pin publish` and `pinpub publish`. Covered by
  `tests/tools/test_cli.py::test_preview_mechanism_and_vulkan`.
- `pin new --template 3d --graphics vulkan` prints one note (Vulkan needs an
  OS with the Vulkan GPU interface) instead of the preview warning; the
  starter's header comment and `pin new --help` no longer say PREVIEW.
- Pipes (Vulkan): the title drops "preview". Same version and same program.

### Added (Vulkan: the driver ships in the SDK)

- **Vulkan first shipped as a preview** ([docs/vulkan.md](docs/vulkan.md)),
  for private and developer use; the entry above ends that. What follows
  describes how it arrived. Nothing changes for projects that do not use it.
- The driver (Mesa V3DV as `libpinvulkan.a`, then `0.1.0-preview.2`) ships
  compressed in `prebuilt/pinvulkan/` with `provenance.json` (Mesa commit,
  patch-set hash, adapter source hashes, library SHA-256). `pin build` unpacks
  and verifies it on first use for projects with `"libs": ["pinvulkan"]`;
  `pin doctor` reports it; `tests/tools/test_vulkan_prebuilt.py` checks it.
  `0.1.0-preview.2` replaces `0.1.0-preview.1` inside rc16, before any
  release: the same driver sources built against the rc16 headers instead of
  rc12 ones. No instruction differs; the library's build identifier does, so
  the driver's `pipelineCacheUUID` changes and saved pipeline caches are
  rebuilt once.
  A locally built library in `lib/aarch64/` is kept and reported.
- `pin new --template 3d --graphics vulkan` now creates a C or C++ starter
  (`templates/vulkan/main.c`). There is no Rust starter yet.
- Packages that link the driver get `"vulkan_driver"` in their manifest.
  (As a preview they also got `"preview": ["vulkan"]` and were refused by
  `pin publish` and `pinpub publish`.) `pin vendor` copies the library for
  projects that use it.
- The driver's startup failures are plain sentences: on an OS without the
  Vulkan GPU interface the game logs one line and exits with status 1.
- The native `pin` creates the same starter. It does not build Vulkan
  projects yet and says to use the Python tool.

### Added (`pinctl ui overlay.settings`: tool only, no ABI or SDK version change)

- `pinctl ui overlay.settings` (Python and native) opens the mini-dash's new
  **Settings** tab, which holds the OS performance overlay's level and
  corner. It needs an OS with that tab; older ones answer with an unknown
  target. Nothing in the headers, libraries or `sdk_min` changes.

### Added (`pin new --graphics`: the 3D template names its graphics API)

- `pin new --template 3d --graphics opengl|vulkan`. `opengl` (pgl, the SDK's
  OpenGL 1.1 subset) is the default, so `--template 3d` alone makes the same
  project as before. `vulkan` was listed but refused at first; it now
  makes a Vulkan starter (see above). `--graphics` with the 2D template is an error.
  The generated 3D sources now say "3D template, OpenGL (pgl)". The native
  `pin` behaves the same.

### Fixed (local dashboard artwork recovery)

- Failed system and app artwork loads retry after five seconds and recover
  sooner when the card becomes ready or an install completes. Successful
  decodes remain cached. Diagnostics identify the affected package/system,
  artwork kind, path and read/decode stage.

### Added (rc15 assigned player input)

- Eight player assignments independent of physical device order. Entry150
  `input_player` returns a 112-byte snapshot of a player's pads, keyboards
  and mice to the active foreground program. Background and overlay callers
  cannot read keyboard state. The ABI remains 1.0; its table is 1224 bytes.
- `pin_input_player` guards older kernels. `pin_player_*` helpers expose
  per-player edges and mouse deltas; the legacy four-pad helpers remain.

### Added (developer mode, dev channel, your own pending versions)

- **Developer mode** (console): the remote tools (pinctl, pairing, `/view`,
  input, deploy, logs) only run while it is on; consoles already paired turn
  it on when they update; `system/devmode` on the key forces it on.
  `PIN_REMOTE_FORCED` (remote_status flags), `pin_shell_devmode_forced()`,
  `pinsys_dev_mode()`. docs/remote-tools.md.
- **Dev channel** (store): game versions are dev or release. libpinsys sends
  `X-Pinstant-Channel: dev` in developer mode (also via libpinshell's store
  requests), so dev builds are listed; `struct pin_store_game` gains `dev`
  and `pending` (both copies of pin_shell.h).
- **Your own pending versions:** libpinsys/libpinshell send the store token
  on catalogue, detail, update-plan and the store's own `/files/` requests,
  so a publisher's console lists and installs its versions awaiting approval
  (`pending` = 1).
- **Tooling:** `pin publish` and `pinpub publish` go to the public store's
  **dev channel** by default; `--channel release` for a release (ask the
  user first; docs/for-ai-agents.md); `pinpub promote <id> <version>`. Both
  print the store and channel before uploading. pinpub keeps one token per
  server; configs that defaulted to the NAS move to the public store.
  docs/publishing.md "Channels", docs/marketplace-api.md.

### Changed (SDK version: one source of truth, build number, minimum)

- **`VERSION` is `1.0.0-rc10`**: while ABI v1 is a draft the SDK is
  `1.0.0-rcN`, N = the ABI rc; whoever bumps the ABI rc bumps `VERSION` and
  `pin_version.h` with it, and `abi_check.py` fails when they disagree
  (`abi_check.py version` runs only that check).
- **Manifests get `sdk_built`**, the exact SDK: `VERSION` plus
  `+<commits>.<hash>` of the SDK checkout (git at build time; `BUILD_INFO`
  in a `pin vendor` copy). Consoles and the store show it as "built with
  SDK …". `sdk_min` (pin.json `"sdk_min"`, older projects `"sdk"`) is the
  oldest SDK the project builds with; `sdk_version` stays, equal to
  `sdk_min`, for older readers. `pin --version` prints the SDK version;
  `pin new` writes `"sdk_min"`; the "project wants SDK" warning only fires
  when this SDK is older than the minimum.

### Added (libpinhttp: HTTP + verified HTTPS for apps and games)

- **`<pinstant/pin_http.h>`, `"libs": ["pinhttp"]`**: a pollable HTTP/1.1
  client with verified TLS 1.2/1.3 (mbedTLS 3.6.8 LTS, vendored in
  `runtime/mbedtls`, Apache-2.0 OR GPL-2.0-or-later). SNI, chain, host name
  and validity dates always checked against Mozilla's roots (built in;
  `sys:/system/certs/cacert.pem` when newer; read-only to "net" programs
  from this console kernel on). Keys only from `sys_random`
  (1 s warm-up retry, then `PIN_HTTP_E_ENTROPY`); dates only from `time_utc`
  (`PIN_HTTP_E_TIME` while unknown). Bounded work per `pin_http_poll()`
  (default 1 ms budget; restartable ECC for TLS 1.2 ECDSA), a bounded
  response buffer per request with backpressure, ranges (206/416 reported),
  redirects that never send credentials to another origin, final URL,
  `pin_http_discard_connections()` for resume/network changes, distinct
  errors (DNS, connect, timeout, TLS, untrusted, host name, expired, not yet
  valid, time, entropy, redirect, status). Docs: `docs/https.md`. Sample:
  `samples/https_get`. Tests: `tests/host/run_https_tests.py`.
- libpinsys `http.c` (internal): per-request transports, `rx_space`
  backpressure hook, final transport errors (`HTTP_ERR_TLS`), round-robin
  polling, longer URLs (2 KiB paths, 4 KiB request heads), over-long
  response header lines are cut instead of failing.
- `pin`: SDK libraries `mbedtls` and `pinhttp`; `pin package` adds the
  mbedTLS licence and the MPL-2.0 roots notice when `pinhttp` is linked.
- `tools/mkcabundle.py`: refresh the built-in roots from curl's `cacert.pem`.
- libpinhttp: TLS session resumption (TLS 1.3 tickets, TLS 1.2 tickets or ids;
  per host:port, up to 8, single use): `pin_http_info()->tls_resumed`,
  `pin_http_stats()` `handshakes_resumed`, `sessions_kept`. `samples/https_get`:
  T = TLS 1.2 only, 64 KB buffers. `pinctl launch` says when the launch waits
  for the running program (the dashboard) to exit. `sys_random` may return
  `PIN_E_AGAIN` while the RNG warms up after boot.
- `mkbootdrive os-package` ships the root bundle as `certs/cacert.pem` +
  `certs/README.md` (`os.json` `ca_bundle`; `--ca-bundle`, `--no-ca-bundle`);
  the console installs it as `sys:/system/certs/` when newer.
- **The default store is `https://pinstant.ezmuze.co.uk`** (`PINSYS_DEFAULT_STORE_URL`,
  libpinshell, `mkbootdrive`; the kernel's `SYSUPDATE_DEFAULT_STORE` matches). It
  moved from the NAS with the same store id and accounts: libpinsys rewrites a
  `stores.json` entry at `http://store.local:8095` with that id (or none) to the
  new address, sign-in kept, and drops a resulting duplicate. The NAS under its
  own id (a dev store added by hand) is left alone.
- **`pin_http_enable_pinsys()`**: libpinsys (store and account calls,
  downloads, installs) and libpinshell's requests accept `https://` servers,
  verified like `pin_http`'s; `pinsys_https_available()`. Store lists and the
  shell server setting accept `https://` addresses. The dashboard links
  `pinhttp` and enables it.

### Added (libc)

- **`<time.h>` `struct tm`** with `gmtime`/`gmtime_r`, `localtime`/`localtime_r`
  (= UTC: the console has no time zones), `mktime`/`timegm` (normalising),
  `strftime` (the C99 and common POSIX conversions), `difftime`, `asctime`,
  `ctime`, `struct timespec`. **`#define PIN_LIBC_HAS_TM`** marks them:
  ports that define `struct tm` themselves wrap it in `#ifndef PIN_LIBC_HAS_TM`.
- **POSIX files:** `<fcntl.h>` `open`/`creat` (`O_*`), `<unistd.h>` `read`,
  `write`, `lseek`, `close`, `fsync`, `rmdir`, `isatty`; `<sys/stat.h>`
  `struct stat`, `stat`, `fstat`, `S_IS*`. They sit on the FILE layer, so the
  same path rules and crash-safe writes apply (a new or truncated file
  appears under its name at `close`). fd 0/1/2 are the std streams.
- **stdio:** `freopen` (also of `stdout`/`stderr`), `tmpfile` (removed at
  `fclose`), `tmpnam`, `setvbuf`/`setbuf` (accepted; streams buffer
  internally), `fseeko`/`ftello`, `fileno`, `fdopen`, `getchar`, `perror`;
  `BUFSIZ`, `FILENAME_MAX`, `FOPEN_MAX`, `L_tmpnam`, `TMP_MAX`, `_IOFBF`/`_IOLBF`/`_IONBF`.
- **string/ctype/stdlib:** `strerror`, `strspn`, `strcspn`, `strpbrk`,
  `strcoll`, `strxfrm`, `strtok`/`strtok_r`, `strndup`, `memrchr`;
  `iscntrl`, `isgraph`, `ispunct`, `isblank`; `strtoll`/`strtoull`/`atoll`/
  `strtold`, `llabs`, `div`/`ldiv`/`lldiv`, `bsearch`; more `errno` codes.
- **`<locale.h>`** (`setlocale`/`localeconv`, the "C" locale only),
  **`<signal.h>`** (`sig_atomic_t`, `signal`/`raise` with no asynchronous
  signals), **`<alloca.h>`** (`__builtin_alloca`).
- The new definitions are weak, so a port's own stand-in still links.
  Host test: `tests/host/run_libc_test.sh` (glibc reference, a host folder
  as the card).

### Added (libm)

- **C99 `<math.h>`** in double and float: `sinh`/`cosh`/`tanh`,
  `asinh`/`acosh`/`atanh`, `exp2`, `expm1`, `log2`, `log1p`, `logb`,
  `ilogb`, `cbrt`, `hypot`, `frexp`, `ldexp`, `scalbn`, `modf`, `remainder`,
  `copysign`, `fmin`/`fmax`/`fdim`, `fma`, `rint`/`nearbyint`,
  `lrint`/`llrint`/`lround`/`llround`, `sincos`, and every `f` form
  (`asinf`, `acosf`, `atanf`, `expf`, `logf`, `log10f`, `fmodf` ...) as a
  real symbol: clang turns `(float)fmod(f, c)` into an `fmodf` call. Float
  forms are within 1 ulp of glibc (`tanhf` 2). Macros: `M_E`, `M_PI_2`,
  `M_PI_4`, `M_1_PI`, `M_2_PI`, `M_SQRT2`, `M_SQRT1_2`, `M_LN2`, `M_LN10`,
  `M_LOG2E`, `M_LOG10E`, `HUGE_VALF`, `isfinite`, `isnormal`, `signbit`,
  `fpclassify`/`FP_*`, the `isgreater` family; `PIN_LIBM_C99` marks the set.
  New definitions are weak, so a port's own `exp2` still links.
- `sqrt`, `floor`, `ceil`, `fabs`, `trunc`, `round` (and `f` forms) stay
  inline in the header and are now also real symbols (function pointers,
  `-fno-builtin` callers).

### Changed (libm)

- `fmod` is exact (it lost precision for large quotients); `sin`/`cos`
  (Taylor to x^19/x^20) and `exp`/`log` (ln 2 in two parts) are more
  accurate: `exp` was 700 ulp off near -700, now 4. libm is built with
  `-fno-builtin`. Host test: `tests/host/run_libm_test.sh` (glibc reference).

### Added (rc7)

- **App type:** `PIN_APP_APP` (3), manifest `"type": "app"`: programs that
  are not games (first: the Moonlight streaming client). Listed under Apps;
  may request the `net` permission.
- **`PIN_ROOT_LOCAL`** (8): the program's own folder on the system drive,
  never synced and never on the card (pairing keys, device identities).
- **`sys_random(buf, n)`** (any app): hardware RNG bytes.
- **Suspend to disk** (entries, events and structs from the console's
  suspend design): `suspend_*`, `app_suspend_list`, `app_resume_id`,
  `app_suspend_delete`, `app_suspend_import`, `PIN_EV_SUSPEND_SAVE`,
  `PIN_EV_RESTORED`, `PIN_LAUNCH_RESUME`, `PIN_BO_VOLATILE`.
- **Storage management** (`apps.manage`, for Settings > Storage):
  `storage_device`, `app_usage`, `app_uninstall`, `app_move`,
  `app_clear_saves`, `job_status`.
- **`input_last_device(&pad_kind)`** (any app): keyboard or pad (and its
  kind) used last, for button hints; `PIN_INPUT_KEYBOARD` / `PIN_INPUT_PAD`.
- **Screensavers** (shells): `screensaver_run(id)` (preview now, returns
  when it ends), `screensaver_inhibit(on)`, and `PIN_LAUNCH_SCREENSAVER` (6)
  for the screensaver apps themselves (`"type": "app"`, category "Screen
  savers"; ended on the first input with no event).
- Table now 98 entries (`PIN_ABI_SIZE_1_0` = 800). Suspend entries return
  `PIN_E_NOSYS` until the kernel implements them; the console implements the
  storage-management calls. Rust mirror in `pinstant-sys`; abi-check
  snapshot `abi-1.0-rc7.json`.

### Added (rc6)

- **Wi-Fi in `net_info`:** `struct pin_net_info` grows from 64 to 112
  bytes (size-versioned: callers passing `size = 64` get 64 bytes, as
  before) with `iface`, `wifi_state`, `ssid[33]`, `rssi_dbm`,
  `wifi_channel`; `PIN_NET_IFACE_ETH/WIFI`, `PIN_WIFI_*` (= the kernel's
  `NET_WIFI_*`). `PIN_NET_LINK`/`CONFIGURED` follow the default interface.
- **`sys_open_page(page)`** (any app): opens the kernel system mini-dash on
  `PIN_SYSPAGE_HOME` / `PIN_SYSPAGE_WIFI` (table now 78 entries,
  `PIN_ABI_SIZE_1_0` = 640). Rust mirror in `pinstant-sys`.
- abi-check snapshot `abi-1.0-rc6.json`.

### Added (rc5)

- **System drive root** `PIN_ROOT_SYSTEM` (7): the system drive's
  `/system/` folder. Read-write with `system`; with only `net` or
  `saves.all` just `stores.json` (+ `.pin-tmp`); `PIN_E_GONE` without a
  system drive.
- **Remote tools** (`system`): `struct pin_remote_status` (64 bytes),
  `struct pin_remote_client` (120 bytes), `PIN_REMOTE_ENABLED/LISTENING` and
  four appended entries `remote_status`, `remote_set_enabled`,
  `remote_client`, `remote_revoke` (table now 77 entries,
  `PIN_ABI_SIZE_1_0` = 632). A shell restarts into another version with
  `sys_exit` (no new entry). Rust mirror in `pinstant-sys`.
- **libpinshell: pin_shell.h 0.7** (`shell_system.c`): dashboard versions
  from `system/shells/<id>/` and `system/shell.json` (list, active /
  running, follow latest, pin, restart) and remote tools, replacing the
  dashboard's weak fallbacks. Store-only versions are not listed yet.
- abi-check snapshot `abi-1.0-rc5.json`.

### Fixed (rc5)

- **Store sign-ins were forgotten on reboot** when the shell started
  before the card was mounted (the list was never read again). libpinsys
  now keeps `stores.json` on the system drive when there is one (migrating
  the card's file once), reads a `stores.json.pin-tmp` left by a power cut,
  and `pinsys_poll()` loads the list once the card or system drive appears.
  `pinsys_stores_location()`. Signing in no longer needs a card when the
  system drive holds the list.

### Added (rc4)

- **Gamepads** (🟥F's proposal): `PIN_PAD_*` buttons, `PIN_PAD_AXIS_*`,
  `PIN_PAD_KIND_*`, `PIN_PAD_SLOTS`; pad semantics of `PIN_EV_PAD_BUTTON`,
  `PIN_EV_PAD_AXIS` and `DEVICE_ADDED/REMOVED`; `struct pin_pad_state`
  (32 bytes) and one appended table entry `input_pad` (table now 73 entries,
  `PIN_ABI_SIZE_1_0` = 600). libpin `pin_pad_connected/down/pressed/
  released/axis/get`; Rust `pinstant::input::pad`. Games can drop local pad
  code fallbacks.
- **Audio semantics** for the four existing entries (resampling, clamps,
  never-blocking writes, mute while paused, `PIN_E_NOSYS` on DVI).
- abi-check snapshot `abi-1.0-rc4.json`.

### Added (rc3)

- **Engines** (PLATFORM_PLAN.md 6d): manifest `"type": "engine"` +
  `provides`, engine-run games with `requires` + `content` (no ELF);
  `pin_boot.engine` -> `struct pin_engine_launch`; roots `PIN_ROOT_ENGINE`,
  `PIN_ROOT_ENGINE_SAVE`; `pin_engine.h` (launch info, engine folders, save
  states). `pin new --kind engine|engine-game` (C, C++, Rust).
- **Overlay tab** (any app): `overlay_set`, `overlay_update`,
  `overlay_slot_image`, `struct pin_overlay_item`, `PIN_EV_OVERLAY_*`;
  `pin_overlay_next`. Rust: `pinstant::engine`, `pinstant::overlay`.
- **Systems and tags** (6e): `provides[].kind` (`system`/`runtime`), system
  metadata + art in the engine package, manifest `tags` (`emulated` /
  `native` are derived).
- **Versioning**: manifest `abi: {major, minor}` (filled by `pin`),
  `build.abi_min_minor`, `PIN_ABI_SIZE_1_<minor>`; `tools/abi-check`
  (layout snapshots, append-only check), `tests/golden` (old-game check),
  `docs/versioning.md`.

### Changed (rc3)

- The ELF note's `abi_min_size` and libpin's `get_abi` request are now the
  same value (whole table, or minor `abi_min_minor`'s).
- `pin_boot._reserved[0]` became `engine` (size unchanged).

### Kernel ABI (rc2)

- `pin_abi.h` v1 (rc2): one append-only function table of 69 entries in
  groups sys, mem, gpu, display, input, fs, time, audio, permissions, card,
  app, net and system. GPU calls shaped like Linux DRM v3d (BOs, submit_cl,
  TFU, CSD, fences). HVS planes committed at vblank.
- `struct pin_boot` with `get_abi(major, min_size)`, launch reasons,
  last app id and exit code, granted permissions.
- Lifecycle events: `PAUSED`, `RESUMED`, `QUIT_REQUEST`, `SUSPENDING`,
  `CARD_REMOVED`; `SESSION_*` reserved. Home key reserved by the OS.
- File roots for games (`GAME`, `SAVE`) and shells (`CARD`, `APPS`, `SAVES`).
- Shell permissions `storage.all`, `apps.manage`, `net`, `saves.all`,
  `system` (checked at the ABI, not enforced by hardware in v1).
- `.note.pinstant` ELF note, `PIN_ABI_HAS`, frozen struct sizes.

### Runtime

- **libpin**: crt0 with its own stack, heap set-up, constructors and
  destructors, `pin_main`, logging, time, exit, input helpers with edges and
  lifecycle state, atomic save helpers, a double-buffered 2D framebuffer with
  an 8x8 font.
- **libc**: freestanding C library; `stdio` files over the ABI with the
  save/game overlay and atomic `.pin-tmp` writes; in-memory files
  (`ramfs_add`).
- **libm**: transcendental functions.
- **pgl**: OpenGL 1.1 subset (GLQuake's) on the V3D 4.2 GPU, with Mesa-derived
  packet packing and precompiled shaders; present hook, stats and HUD line.
- **C++**: freestanding runtime (operator new/delete over the SDK heap,
  static constructors and destructors, guards) and a small STL subset
  (`<array>`, `<algorithm>`, `<utility>`, `<type_traits>`, ...).
- **Rust**: crates `pinstant-sys` (FFI), `pinstant` (safe API) and
  `pinstant-gl` (pgl bindings).
- **libpinsys**: marketplace client, resumable downloads, package installs,
  chained delta updates, device-code sign-in, cloud save sync, server clock.

### Tools

- **`pin`**: `doctor`, `new` (templates `2d`/`3d`, languages `c`/`cpp`/`rust`),
  `build`, `check`, `package`, `run` (`--card`, `--to`), `publish`, `art`,
  `vendor`, `sdk`.
- **pinpkg**: deterministic ustar + zstd packages with sha256 per file;
  manifest validation including type, permissions and the art rules.
- **pinpub**: marketplace publishing CLI.
- **tools/shaders**: the Mesa-based reference tooling that regenerates pgl's
  precompiled shaders (`runtime/v3d/pgl_shaders.h`).

### Art

- Game art set (PLATFORM_PLAN.md 4a): icon, hero, logo, card, cover in the
  package; screenshots and video on the store. Exact sizes and opacity are
  validated; `pin art` writes placeholders.

### Samples and ports

- Samples: `hello`, `hello-cpp`, `hello-rust`, `saves`, `triangle`,
  `triangle-rust`, `shell`.
- Quake (GLQuake) port on pgl at 1280x720 with lifecycle handling and
  original art (GPL-2.0).

### Tests and docs

- Host tests for libpinsys (installs, chained deltas, tamper rejection,
  inbox).
- Documentation in `docs/`.

### History

| Commit | Change |
|---|---|
| `91cce94` | Baseline: Pinstant SDK work in progress |
| `b14fba8` | SDK runtime, ABI rc2, pin tool, samples and Quake port build |
| `a763d8a` | Marketplace API reference (docs/marketplace-api.md) |
| `1b112f2` | C++ support: freestanding runtime, STL subset headers, hello-cpp |
| `cd0fe2b` | Rust support: pinstant-sys/pinstant/pinstant-gl crates, hello-rust and triangle-rust samples, docs/rust.md |
| `61e664e` | Marketplace API: art set (4a) docs; pinpub art upload kinds |
| `2b16fe2` | libpinsys: marketplace client, installs, chained deltas, sign-in, save sync |
| `b9ebe91` | Game art set (PLATFORM_PLAN 4a), Quake v2 art, pin publish over pinpub |
| `a0ec6a0` | Shell sample, apps/dashboard placeholder, manifest type/permissions |
| `9c88939` | tools/shaders: V3D shader reference tooling, pin shaders |
