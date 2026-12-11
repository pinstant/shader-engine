# Versioning

Pinstant has two version numbers that change for different reasons:

| What | Where | Changes when |
|---|---|---|
| **Kernel ABI** `MAJOR.MINOR` | `PIN_ABI_MAJOR` / `PIN_ABI_MINOR` in `include/pinstant/pin_abi.h` | the contract between programs and the console kernel grows (minor) or breaks (major) |
| **SDK** `X.Y.Z` (semver; `X.Y.Z-rcN` while ABI v1 is a draft) | `VERSION` (the one source of truth), `pin_version.h`, `CHANGELOG.md`, git tag `sdk-vX.Y.Z` | anything in the SDK changes: libraries, tools, docs |

A program carries its own copy of the SDK runtime. So **only the ABI decides
whether an old program runs on a new console**. The SDK version is
information: it tells you which tools built the program.

## The kernel ABI

`pin_abi.h` is the only interface between a program and the kernel.

- **One owner.** 🟧E (the SDK owner) is the only one who edits `pin_abi.h`.
  - Other agents and people propose additions, either as a PLATFORM_PLAN.md
    changelog line or as a question to the owner, and the owner merges them.
  - The kernel keeps a base declaration and an ordered extension table; the composition project checks their layout against the SDK.
- **Draft until the freeze.** The SDK is currently `1.0.0-rc17`. ABI v1.0 includes the shipped base and appended calls; do not change existing offsets or layouts. It includes:
  - core, display and input, including gamepads;
  - audio;
  - storage and saves;
  - net;
  - engines and the overlay tab;
  - the shell calls.
- **After the freeze**, only these changes are allowed within a major:
  - **Append a batch** of new table entries at the end of `struct pin_abi`,
    new structs, new constants or event types, or a new meaning for
    `_reserved` bytes. Each batch does three things:
    1. bumps `PIN_ABI_MINOR`;
    2. adds `#define PIN_ABI_SIZE_1_<minor> <table size>`;
    3. adds a CHANGELOG entry.
  - **Never** change an existing entry, signature, struct size or layout,
    constant value or meaning.
  - **A breaking change means a new major.** The kernel keeps serving every
    old major forever, and `get_abi(major, min_size)` picks the major.

### How programs ask for the ABI

- The ELF note (`.note.pinstant`) holds `abi_major` and `abi_min_size`, the
  table size the program needs. libpin's crt asks `get_abi` for exactly that
  size. The loader refuses a program whose major or size the kernel doesn't
  serve, and the dashboard says **"Update your console to play"**.
- By default a program needs the **whole table of the header it was built
  with**. A game built with SDK 1.1 (ABI 1.1) therefore needs a 1.1 kernel.
- To also run on older kernels, set `"build": {"abi_min_minor": 0}` in
  `pin.json`, and guard **every** newer call:

  ```c
  if (PIN_ABI_HAS(pin_abi(), overlay_set)) pin_abi()->overlay_set(...);
  ```

  The `pin_*` wrappers already do this. They return `PIN_E_NOSYS` when the
  call is missing.

### The manifest records it

`pin build` writes these fields into the package manifest. Don't set them
yourself.

| Field | Meaning |
|---|---|
| `sdk_built` | the exact SDK that built it: `VERSION` + `+<commits>.<hash>`, e.g. `"1.0.0-rc10+157.abcdef0"` (shown as "built with SDK …") |
| `sdk_min` | the oldest SDK the project builds with: pin.json `"sdk_min"` (older projects: `"sdk"`), else this SDK's `VERSION` |
| `sdk_version` | the same as `sdk_min`; the key older consoles, dashboards and stores read. Show `sdk_built` when it is there, else this |
| `sdk_api` | the ABI major (kept for older tools) |
| `abi` | `{"major": 1, "minor": N}`: the **oldest kernel ABI the program needs** (the header's minor, or `build.abi_min_minor`) |

- The **marketplace** shows the required ABI. It flags or hides games that
  need a newer minor than the console reports (`sys_info.abi_minor`).
- The **kernel and dashboard** refuse such games with "Update your console
  to play".
- Engine-run games have no `abi`. Their engine does.

## The SDK version

The SDK version follows [semver](https://semver.org/):

| Release | When |
|---|---|
| **1.0.0** | released when ABI v1 freezes (the audio, gamepad and engine work landing before then is part of it) |
| **minor** (1.1.0, …) | new features, including every new ABI minor |
| **patch** (1.0.1, …) | fixes only |
| **major** (2.0.0) | only for a new ABI major, or tools that break existing projects |

### VERSION, the build number and the ABI rc

- **`VERSION` is the one source of truth.** `pin build`, `pin package`,
  `pin --version`, `pin doctor`, the ELF note (`PIN_SDK_VERSION`, at most
  15 characters) and the manifest all take the version from it.
- **While ABI v1 is a draft, `VERSION` is `1.0.0-rcN`**, N = the ABI rc
  (the newest rc named in `pin_abi.h`'s "ABI v1 status" paragraph). **Whoever
  bumps the ABI rc bumps `VERSION` and `include/pinstant/pin_version.h` in the
  same commit.** `tools/abi-check/abi_check.py` fails (exit 1) when they
  disagree, or when `VERSION` keeps an `-rc` after the ABI is frozen;
  `abi_check.py version` runs only that check (no clang needed).
- **The build number is not stored.** `pin` adds `+<commit count>.<short
  hash>` of the SDK checkout at build time (`git rev-list --count HEAD`,
  `git rev-parse --short=7 HEAD`). A copy without git (`pin vendor`) keeps the
  checkout's in a `BUILD_INFO` file; with neither, the version alone is used.
- **pin.json `"sdk_min"`** is the oldest SDK a project builds with (`pin new`
  writes the current `VERSION`). `pin` warns when it is newer than the SDK
  building it. The old key `"sdk"` is still read; a minimum without `-rc`
  (the `"1.0.0"` older projects have) is met by its rcs.
- Library SDK ranges and compat records (`lib.json`, the registry) use
  `MAJOR.MINOR.PATCH` only: the `-rc` is dropped there.

Each release does four things:

1. Set `VERSION` and `include/pinstant/pin_version.h`.
2. Move the `[Unreleased]` CHANGELOG section under the new version and date.
   It must state **"Targets ABI x.y · needs kernel ABI x.y"**.
3. Run the checks below.
4. Commit, then add an annotated tag:

   ```sh
   git tag -a sdk-v1.0.0 -m "Pinstant SDK 1.0.0 (ABI 1.0)"
   ```

### Previews

A preview is a feature the SDK ships before it is ready for the store. Today
there is none. **Vulkan** ([vulkan.md](vulkan.md)) was the first: it arrived
as a preview and left preview inside rc16, before rc16 was released, so
leaving preview did not change `VERSION`. A feature that leaves preview after
the release that introduced it does so with a new SDK version.

- Adding a preview is an SDK change like any other. Vulkan arrived with
  **rc16**, an rc that adds no table entry and changes no layout. Because
  `VERSION` becomes every new project's `sdk_min`, and a dashboard compares
  that with the SDK it was built with before it updates an installed
  package (automatic update or sideloaded update; a first install is not
  checked), **an installed project that moves to rc16 is only updated on a
  console whose dashboard was built with SDK rc16 or later.** Existing
  projects keep the `sdk_min` in their `pin.json`.
- A shipped library such as the Vulkan driver has **its own version**,
  recorded with the shipped files (`prebuilt/pinvulkan/provenance.json`) and
  in each package that uses it (manifest `vulkan_driver`). Together with `sdk_built` this says exactly
  what a package was built from. A new driver build changes this version;
  it changes `VERSION` only when the SDK owner decides the change needs it.
- A package that uses a preview is marked in its manifest
  (`"preview": ["<feature>"]`), and `pin publish` / `pinpub publish` refuse
  it. `pin` adds the marker for libraries in its `PREVIEW_LIBS` table; a
  project can also declare one in `pin.json`. A feature that has left
  preview is listed in `PREVIEW_GRADUATED` (`vulkan`): its marker is dropped
  when packaging and no longer stops a publish.
- A preview is statically linked like the rest of the SDK runtime: a shipped
  program keeps what it was built with until it is rebuilt.
- What a preview may change, what is already frozen and what must be true
  before it leaves preview is written in its guide. Vulkan's guide records
  that it left preview by the owner's decision with those conditions unmet.

## Compatibility checks

Run these before every commit that touches `pin_abi.h`, and before every
release.

```sh
python tools/abi-check/abi_check.py        # layout vs. every snapshot
python tests/golden/golden.py check        # old binaries vs. the current header
```

- **`tools/abi-check`** compiles `pin_abi.h` for aarch64 with clang. It
  compares every struct (size, alignment, field offsets and types), every
  table entry (offset = call number) and every `PIN_*` constant against the
  snapshots `tools/abi-check/abi-*.json`.
  - Only appends pass: new table entries at the end, new structs and
    constants, and named fields inside old `_reserved` or `_pad` bytes.
  - A difference from a **frozen** snapshot is an error.
  - A difference from a draft (`-rc`) snapshot is a warning.
  - At the freeze, run `abi_check.py snapshot 1.0 --frozen`. Then take one
    frozen snapshot per released minor (`1.1`, …).
- **`tests/golden`** keeps `samples/hello` binaries built against older
  ABIs (`hello-abi-1.0.elf` from the freeze on). `check` verifies that each
  one still passes `pin check` and that the current header serves its
  major and table size. The kernel side (🟦A) installs
  `hello-abi-*.tar.zst` on each new kernel: it must start, draw, and return
  to the dashboard. Add a golden binary with `golden.py make <abi>` at each
  ABI release.
- The Rust crate `pinstant-sys` asserts the same sizes and offsets at
  compile time. Building any Rust sample catches a mismatch.

## For AI agents

- Never edit `pin_abi.h`. Propose the change to its owner instead.
- Never set `abi`, `sdk_api`, `sdk_version`, `entry` or `files` in
  `pin.json`. `pin` fills them in.
- To support older consoles, use `build.abi_min_minor` plus `PIN_ABI_HAS`
  checks. Never lower it without the guards.
- Bump the game's own `manifest.version` on every publish. That number is
  unrelated to both version numbers above.
