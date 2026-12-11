# Getting started

This guide takes you from a clean PC to a game package you can copy onto a
Pinstant card. It covers C and C++. For Rust, also read [rust.md](rust.md).

## 1. Install the tools

| Tool | Needed for | Notes |
|---|---|---|
| Python 3.8+ | everything (`pin` is a Python script) | |
| LLVM: `clang`, `ld.lld`, `llvm-ar` (15 or newer, with AArch64) | building | Windows: `winget install LLVM.LLVM`. Debian/Ubuntu: `apt install clang lld llvm`. macOS: `brew install llvm lld`. |
| zstd: the Python `zstandard` module **or** the `zstd` command | packaging | `pip install zstandard` is the easy way. |
| Rust + `aarch64-unknown-none` target | Rust games only | `rustup target add aarch64-unknown-none` |

`pin` looks for LLVM on `PATH`, in `C:\Program Files\LLVM\bin` on Windows,
in the usual Homebrew and `/usr/lib/llvm-15..18/bin` folders, and as
versioned names such as `clang-15`. If it cannot find LLVM, set `PIN_LLVM` to
the folder that holds `clang`.

You do not need a GCC cross compiler. The SDK ships its own libc, libm and
linker script, so a stock LLVM is enough.

## 2. Put `pin` on your PATH

`pin` lives in `tools/` of the SDK:

- Windows: `tools\pin.cmd` (runs `python tools\pin.py`)
- Linux/macOS: `tools/pin` (runs `python3 tools/pin.py`)

Add `tools/` to `PATH`, or call `python <sdk>/tools/pin.py ...` directly.

## 3. Check the toolchain

```sh
pin doctor
```

`pin doctor` prints the SDK version and ABI major, the Python version, where
it found `clang`, `ld.lld` and `llvm-ar`, which zstd it will use, whether
`tools/pinpub` is present, and the Rust status (optional). It ends with
`doctor: OK` or `doctor: problems found`.

## 4. Create a project

```sh
pin new com.example.mygame            # 2D template in C, folder ./mygame
pin new com.example.space --template 3d --title "Space"      # 3D with OpenGL (pgl)
pin new com.example.orbit --template 3d --graphics opengl    # the same, said in full
pin new com.example.boxes --lang cpp
pin new com.example.rusty --lang rust --template 3d
```

| Option | Meaning |
|---|---|
| `<id>` | Reverse-DNS id: lowercase `[a-z0-9-]` parts joined by dots, at most 64 characters. It can never change once published. |
| `[dir]` | Target folder. Default: the last part of the id. |
| `--template 2d` | (default) A CPU framebuffer with a box you move with the arrows. |
| `--template 3d` | A spinning triangle drawn by the GPU. `--graphics` picks the graphics API. |
| `--graphics opengl` | (default for `--template 3d`) OpenGL through pgl, the SDK's OpenGL 1.1 subset. Adds `"libs": ["pgl"]`. |
| `--graphics vulkan` | A Vulkan starter (C or C++ only) that shows a changing clear colour. Adds `"libs": ["pinvulkan"]`. Needs an OS with the Vulkan GPU interface, which the release OS does not have yet: see [vulkan.md](vulkan.md). |
| `--lang c\|cpp\|rust` | Language of the template. Default `c`. |
| `--title T` | Store title. Default: made from the id. |

`--graphics` only applies to `--template 3d`. The 2D template draws on a CPU
framebuffer and has no graphics API to choose, so `--graphics` with it is an
error.

`pin new` also writes placeholder art into `media/` (see `pin art` in
[packaging.md](packaging.md#art)) and a `.gitignore` for `build/` and `dist/`.

## 5. Build, package, run

```sh
cd mygame
pin build            # compile + link build/game.elf, check it, stage build/pkg/
pin package          # build + write dist/<id>-<version>.tar.zst
pin run --card E:    # package + copy into E:\pinstant\inbox\
pin run --to /tmp/x  # package + copy into any folder
```

- `pin build` also builds the SDK libraries in `lib/aarch64/` the first time
  (and again when SDK sources change). `pin sdk` rebuilds only those;
  `pin sdk --force` rebuilds them from scratch.
- `pin check build/game.elf` validates an ELF on its own. A good result looks
  like this:

  ```
  pin check: OK  AArch64 static PIE, 3 PT_LOAD, image 1234567 bytes, entry 0x0, 42 R_AARCH64_RELATIVE relocs, ABI v1, SDK 1.0.0
  ```

- `pin run --card` needs a card that already has a `/pinstant` folder. Put
  the card in the console once and choose "Use this card" or Format.
  The dashboard offers to install packages it finds in `pinstant/inbox/`.
- `-v` (`pin -v build`) prints every compiler and linker command.

## 6. Project layout

```
mygame/
  pin.json          project file: manifest + build settings
  src/main.c        your code (pin_main is the entry point)
  media/            icon.png, hero.png, logo.png, card.png, cover.png
  store/            optional: screenshots/*.png|jpg and video.mp4 for pin publish
  build/            generated: obj/, game.elf, game.map, pkg/ (staged package)
  dist/             generated: <id>-<version>.tar.zst
```

Your program starts at `int pin_main(int argc, char **argv)`. Return from it
(or call `pin_exit(code)`) to go back to the dashboard. See
[architecture.md](architecture.md) for what happens before and after.

## 7. pin.json

`pin.json` has three top-level keys. `manifest` and `build` are required.

```json
{
  "sdk_min": "1.0.0-rc10",
  "manifest": {
    "id": "com.example.mygame",
    "title": "My Game",
    "version": 1,
    "version_name": "0.1.0",
    "creator": { "id": "example", "name": "Example" },
    "category": "Arcade",
    "age_rating": { "system": "PEGI", "value": 3 },
    "description": "My Game for Pinstant.",
    "license": "Proprietary",
    "links": [],
    "media": {
      "icon": "media/icon.png", "hero": "media/hero.png", "logo": "media/logo.png",
      "card": "media/card.png", "cover": "media/cover.png"
    }
  },
  "build": {
    "sources": ["src/*.c"],
    "include": ["src"],
    "libs": [],
    "defines": [],
    "cflags": ["-Wall"],
    "stack_size": 1048576,
    "data": []
  }
}
```

### `sdk_min`

The oldest SDK the project builds with (`pin new` writes the SDK you created
it with; older projects have `"sdk"`, which is still read). If the SDK you
build with is older, `pin` prints a warning (it still builds). The package
records it as `sdk_min` and the exact SDK used as `sdk_built`
(`pin --version` prints it). Use `pin vendor` to copy the SDK into
`<project>/pinstant-sdk/` and build with that exact copy.

### `manifest`

The package manifest without the fields `pin` fills in. Every field is
described in [packaging.md](packaging.md#manifest-fields). `pin` adds `entry`
(`game.elf`), `sdk_api` (the ABI major), `sdk_version` / `sdk_min` / `sdk_built` and `files` itself;
it also adds a default `media` set if you leave `media` out.

### `build`

| Field | Default | Meaning |
|---|---|---|
| `sources` | `["src/*.c"]` (C), none (Rust) | Glob patterns relative to the project. `**` works. Files ending `.cpp`, `.cc`, `.cxx`, `.c++` compile as C++. A pattern that matches nothing is an error. |
| `include` | `[]` | Extra include folders (`-I`). |
| `libs` | `[]` | Extra SDK libraries: `"pgl"` (OpenGL 1.1 subset), `"pinhttp"` (HTTP + verified HTTPS, [https.md](https.md)), `"pinsys"` (shell library), `"pinshell"`, `"pinui"`. `libpin`, `libc` and `libm` are always linked. |
| `defines` | `[]` | Preprocessor defines, e.g. `"DEBUG=1"` (becomes `-DDEBUG=1`). |
| `cflags` | `[]` | Extra compiler flags, added after the SDK's flags. |
| `cxx_std` | `"c++17"` | C++ standard for C++ files (`-std=`). |
| `ldflags` | `[]` | Extra linker flags, added at the end of the `ld.lld` command. |
| `stack_size` | `1048576` | Bytes of game stack. Stored in the ELF note; crt0 switches to this stack. |
| `data` | `[]` | Files or folders to copy into the package: `[{"from": "data/id1", "to": "id1"}]`. `from` is relative to the project, `to` to the package root (default `.`). `to` may not leave the package. |
| `licenses` | `[]` | Extra licence files copied into the package's `licenses/` folder (by file name). |
| `media_dir` | `"media"` | Folder copied into the package as `media/`. |
| `lang` | (none) | `"rust"` builds a Cargo staticlib first. `pin new --lang cpp` writes `"cpp"`, which is informational. |
| `cargo` | `"."` | Rust only: folder with `Cargo.toml`. |
| `rustflags` | `[]` | Rust only: extra `RUSTFLAGS`. |
| `cargo_args` | `[]` | Rust only: extra `cargo build` arguments. |

Every C/C++ file is compiled with
`--target=aarch64-none-elf -mcpu=cortex-a72 -fPIE -fvisibility=hidden -nostdinc -O2 -ffunction-sections -fdata-sections -fno-math-errno -g0`,
plus `-DPINSTANT=1` and `-DPIN_GAME_ID="<id>"`. C++ files also get
`-std=<cxx_std> -fno-exceptions -fno-rtti`.

## 8. Next steps

- [architecture.md](architecture.md): how a game runs on the console.
- [graphics-pgl.md](graphics-pgl.md), [input.md](input.md),
  [files-and-saves.md](files-and-saves.md): the APIs you use every frame.
- [packaging.md](packaging.md) and [publishing.md](publishing.md): art,
  versions and the marketplace.
- [porting-guide.md](porting-guide.md): bring an existing C engine over.
- [for-ai-agents.md](for-ai-agents.md): the short rule list for AI agents.
