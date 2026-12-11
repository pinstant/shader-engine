# Writing Pinstant games in Rust

Pinstant games can be written in Rust with `#![no_std]` + `alloc`. The Rust
code is built by Cargo as a static library and linked by `pin build` together
with the SDK's normal C runtime (crt0, libpin, libc, optionally pgl), so a Rust
game is the same kind of `game.elf` as a C game and is packaged the same way.

## Setup

1. Install Rust with rustup (https://rustup.rs). The stable toolchain is
   enough; nightly is not needed.
2. Add the bare-metal AArch64 target:

       rustup target add aarch64-unknown-none

3. Check: `pin doctor` prints `cargo`, `rustc` and whether
   `aarch64-unknown-none` is installed. (The usual LLVM tools are still
   needed: `pin build` links with `ld.lld`.)

## New project

    pin new com.example.mygame --lang rust              # 2D (framebuffer)
    pin new com.example.my3d   --lang rust --template 3d  # 3D with OpenGL (pgl, an OpenGL 1.1 subset)

`--template 3d` is the same as `--template 3d --graphics opengl`.
`--graphics vulkan` (see [vulkan.md](vulkan.md)) has no Rust starter yet: with `--lang rust` it stops with an error.

This writes `pin.json`, `Cargo.toml`, `src/lib.rs` and placeholder media.
Then `pin build`, `pin package`, `pin run` work as for C.

## Project layout

    mygame/
      pin.json          manifest + build settings ("lang": "rust")
      Cargo.toml        crate-type = ["staticlib"], path deps on the SDK crates
      src/lib.rs        #![no_std] game code, ends with pinstant::main!(game)
      media/            icon.png, banner.png

`Cargo.toml`:

```toml
[package]
name = "mygame"
version = "0.1.0"
edition = "2021"

[lib]
crate-type = ["staticlib"]

[dependencies]
pinstant = { path = "<sdk>/rust/pinstant" }
# pinstant-gl = { path = "<sdk>/rust/pinstant-gl" }   # for 3D (also "libs": ["pgl"])

[profile.release]
panic = "abort"
opt-level = 3
lto = true
codegen-units = 1

[profile.dev]
panic = "abort"
```

Other `no_std` crates from crates.io work as usual if they support
`no_std` + `alloc` (disable their `std` feature).

## pin.json "build" fields for Rust

| field        | meaning |
|--------------|---------|
| `lang`       | `"rust"`: build a Cargo crate and link its staticlib |
| `cargo`      | crate directory, relative to pin.json (default `"."`) |
| `libs`       | `["pgl"]` when you use pinstant-gl |
| `stack_size` | bytes of stack (ELF note), as for C |
| `data`       | files to copy into the package, as for C |
| `rustflags`  | extra `RUSTFLAGS` (optional) |
| `cargo_args` | extra `cargo build` arguments, e.g. `["--features", "x"]` (optional) |
| `sources`    | optional extra C sources to compile and link with the crate (plus `include`, `cflags`, `defines` as for C) |

What `pin build` does for `"lang": "rust"`:

1. `cargo build --release --target aarch64-unknown-none` in the crate
   directory, with
   - `CARGO_TARGET_DIR=<project>/build/cargo`
   - `RUSTFLAGS=-C relocation-model=pie -C target-cpu=cortex-a72` (+ `rustflags`)
   - `CARGO_PROFILE_RELEASE_PANIC=abort`
2. finds the `lib<name>.a` Cargo produced and puts it first inside the
   linker's `--start-group ... --end-group` with libpgl/libpin/libc/libm, so
   references in both directions resolve;
3. links with `ld.lld` as a static PIE and runs the usual ELF check (only
   `R_AARCH64_RELATIVE` relocations, no PLT/TLS, Pinstant note).

The crate's own copy of `compiler_builtins` comes inside the staticlib; the
`memcpy`/`memset`/... the game ends up with are the SDK libc's.

## Crates

All three are in `rust/` in the SDK (MIT).

### `pinstant` (safe API)

```rust
#![no_std]
extern crate alloc;

use pinstant::fb::{Filter, Framebuffer};
use pinstant::input::{self, Event, Key};
use pinstant::{fb_print, pin_log, rgb, save, sys, time};

fn game() -> i32 {
    let mut fb = Framebuffer::new(640, 360).expect("framebuffer");
    fb.set_filter(Filter::Nearest);
    pin_log!("started: {}", sys::game_id());
    while !input::quit_requested() {
        input::update();                               // once per frame
        if input::pressed(Key::ESCAPE) { break; }
        for ev in input::events() {
            if let Event::Suspending = ev { let _ = save::write("slot1.sav", b"..."); }
        }
        fb.clear(rgb(16, 24, 48));
        fb_print!(fb, 16, 16, 2, rgb(255, 255, 255), "t = {:.1}", time::seconds());
        fb.present();                                  // vsync
    }
    0
}

pinstant::main!(game);
```

- `pinstant::main!(f)` defines the C entry `pin_main` that the SDK's crt0
  calls. `f` is `fn() -> ()`, `fn() -> i32` or `fn() -> Result<(), E: Debug>`;
  the result is the exit code. Arguments: `sys::args()`.
- `log`: `pin_log!`, `pin_debug!`, `pin_warn!`, `pin_error!` (core::fmt into
  a 512-byte stack buffer, newline appended), `log::line(level, &str)`.
- `time`: `now_us()`, `seconds()` (since game start), `sleep_us()`, `utc()`.
- `input`: `update()`, `down/pressed/released(Key)`, `shift()`,
  `quit_requested()`, `paused()`; `events()` iterates this frame's events
  (`KeyDown { key, repeat, mods }`, `KeyUp`, `QuitRequest { grace_ms }`,
  `Paused`, `Resumed { paused_us }`, `Suspending`, `CardRemoved`,
  `Other(raw)`); `poll()` for raw polling instead of `update()`.
  `Key` constants are USB HID usages (`Key::A`, `Key::N1`, `Key::LEFT`, ...),
  `Key::to_ascii(shift)`.
- `save`: `write(path, &[u8])` (atomic), `read(path, &mut buf) -> size`,
  `load(path) -> Vec<u8>`, `delete`, `exists`, `free_bytes`,
  `load_game_file` (read-only install folder).
- `fb`: `Framebuffer::new(w, h)`, `clear`, `rect`, `pixel`, `text`,
  `text_fmt` / `fb_print!`, `pixels_mut()`, `set_filter`, `present`;
  `screen_size()`; `rgb(r, g, b)`.
- `sys`: `game_id()`, `args()`, `exit(code)`, `boot()`, `abi()` (raw kernel
  table), `heap_used()/heap_size()`, `cache_clean()`.
- `Error`: a negative `PIN_E_*` code (`Error::NOENT`, ...).

Cargo features (both on by default):

- `allocator`: `#[global_allocator]` over the SDK heap (libc `malloc`, 16-byte
  aligned; larger alignments are over-allocated). Turn off to bring your own.
- `panic-handler`: on panic, log `panic: <message> at file:line:col` at
  Error level and exit with code 101. Turn off to define your own
  `#[panic_handler]`.

    pinstant = { path = "...", default-features = false, features = ["allocator"] }

### `pinstant-sys` (raw FFI)

Hand-written `#[repr(C)]` bindings for `include/pinstant/pin_abi.h` (every
struct, with the ABI sizes asserted at compile time, every constant, the full
`pin_abi` function table in order, `__pin_abi`, `pin_abi_has!`) and libpin
(`pin.h`, `pin_input.h`, `pin_save.h`, `pin_gfx.h`), plus libc
`malloc/calloc/realloc/free`. Re-exported as `pinstant::ffi`.

### `pinstant-gl` (3D)

`pinstant_gl::gl` is the exact OpenGL 1.1 subset in `include/GL/gl.h`
(constants + `unsafe` functions, C names). The pgl control functions are
safe wrappers: `init(w, h)`, `swap()`, `shutdown()`, `width()`, `height()`,
`set_filter()`, `stats()`, `hud()`, `set_present_hook()`. Needs
`"libs": ["pgl"]` in pin.json. See `samples/triangle-rust`.

## Samples

- `samples/hello-rust`: the `hello` sample in Rust (box, text, typing).
- `samples/triangle-rust`: the `triangle` sample with pinstant-gl.

## Limits

- `no_std` only: there is no `std` (no `std::fs`, `std::thread`,
  `println!`). Use `alloc` (`Vec`, `String`, `Box`, `BTreeMap`, ...) and the
  `pinstant` modules.
- One thread. The kernel runs a game on one core; there are no threads or
  atomics-based blocking. `static` state needs `Sync` wrappers or
  `UnsafeCell` as in any `no_std` single-core program.
- `panic = "abort"`: no unwinding, `catch_unwind` is unavailable; a panic
  logs and ends the game (exit code 101).
- Floating point/NEON are available (the hard-float `aarch64-unknown-none`
  target), and `f32::sqrt` etc. need `libm`-style crates or `core` intrinsics,
  since `core` has no math functions (use the `libm` crate, or declare the SDK
  libm functions, e.g. `unsafe extern "C" { fn sin(x: f64) -> f64; }`; the `f32`
  variants in math.h are inline C wrappers, not linkable symbols).
- The target compiles unaligned loads/stores byte by byte (`+strict-align`).
  Games run with the MMU and caches on, so you may opt out for speed with
  `"rustflags": ["-C", "target-feature=-strict-align"]`; rustc warns that this
  flag is unstable and may reject it in a future release.
- Only `R_AARCH64_RELATIVE` relocations are allowed in the ELF; the flags
  above guarantee that for Rust code. Don't add `-C relocation-model=static`
  or link-args: `pin build` does the linking.
- `pin vendor` does not copy `rust/` yet: vendored projects point their
  `Cargo.toml` path dependencies at an SDK checkout.
