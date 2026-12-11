# Native SDK tools

The Rust tools in `rust/pin-cli` provide `pin`, `pinctl` (`pin ctl`) and
`pinpub` (`pin pub`). They run on the development PC. Console programs remain
freestanding AArch64 binaries; no host operating system is added to the console.

The existing `tools/pin`, `tools/pin.cmd`, and other SDK launchers still run
Python. Switching those launchers is a separate user review step. Use the native
binary by its full path while comparing it with the reference tools.

## Install a tested binary

Use the Windows x86_64 or Linux x86_64-musl release bundle for the host. Keep all
three binaries in a directory of your choice and either put it on `PATH`, or use
their full paths. Point `PINSTANT_SDK` at the SDK checkout or vendored SDK:

```powershell
$env:PINSTANT_SDK = 'C:\Projects\PinstantSDK'
& 'C:\Tools\pinstant\pin.exe' doctor
& 'C:\Tools\pinstant\pin.exe' build C:\Projects\my-game
```

```sh
export PINSTANT_SDK="$HOME/projects/PinstantSDK"
chmod +x /path/to/pinstant/pin /path/to/pinstant/pinctl /path/to/pinstant/pinpub
/path/to/pinstant/pin doctor
/path/to/pinstant/pin build /path/to/my-game
```

Without `PINSTANT_SDK`, tools look for the SDK above their executable directory.
The SDK supplies headers, runtime sources, templates, certificate roots and shader
captures. LLVM (`clang`, `ld.lld`, `llvm-ar`) remains required to build console
programs. Rust games additionally need Cargo, rustc and `aarch64-unknown-none`.
Project-defined media generators remain project dependencies.

Windows releases statically link the CRT and depend only on Windows system DLLs.
Linux musl releases have no ELF interpreter or shared-library dependencies.
Verify the bundle's SHA256 checksums before using its binaries.

## Command coverage and compatibility

All SDK CLI routes are native: project new/art/build/check/package/run/vendor,
doctor/sdk/shaders/shader; stores and high-level publish; library consumer and author
commands; low-level publisher; console control; package validator/USTAR builder;
boot-drive FAT image writers/staging/OS packages/disk operations; ABI checker;
and certificate bundle generator. Native compression, PNG rendering, TLS and XML
decoding are linked into the executable.

`pin doctor` describes the native runtime, built-in zstd and publisher, rather than
reporting Python modules. PNG files are compared by decoded pixels. Compressed
archives can differ between zstd versions; decompressed deterministic USTAR bytes
are compared exactly. Informational wall-clock timestamps are excluded from
artifact comparisons. Malformed archives, paths and truncated ELF input can fail
earlier with clearer errors than the Python tools. Invalid-choice diagnostics
follow the validated reference baselines: Python 3.14 on Windows and Python 3.10
on Linux.

For one release, explicitly request the reference implementation with `PIN_PY=1`.
It selects the corresponding Python script for each entry point; it never
silently substitutes Python when native work fails. `PIN_PYTHON` can select the
Python executable. Python dependencies for that opt-in fallback remain the ones
documented elsewhere in the SDK. Normal native commands need no Python or pip
packages. `PIN_REQUIRE_NATIVE=1` can be set in verification jobs; all command
routes work natively. Do not combine it with an intentional `PIN_PY=1` fallback.

Deployment and reboot require a fresh console status with no foreground game and
at least 120 seconds since real input; unknown status fails closed. The current
handover campaign explicitly authorized `PINCTL_ALLOW_ACTIVE_USE=1` for that
campaign's deploy/reboot work. It prints a notice and applies only to that process.
It does not bypass console locks or deployment/reboot authorization.

Disk formatting commands print checked PowerShell scripts; they do not execute
them. `write`, `arm`, `disarm`, and `eject` operate only when explicitly invoked.
The writer verifies the expected volume label before writing and hashes copied
files. The test suite does not execute physical disk operations.

## Build and verify

From the SDK root, on Windows with Rust and the MSVC build tools installed:

```powershell
$env:RUSTFLAGS = '-C target-feature=+crt-static'
cargo build --manifest-path rust/pin-cli/Cargo.toml --release --bins --target-dir rust/pin-cli/target/static-windows
python rust/pin-cli/tests/inspect_static.py rust/pin-cli/target/static-windows/release
```

On Linux with Rust and a musl C toolchain:

```sh
rustup target add x86_64-unknown-linux-musl
RUSTFLAGS='-C target-feature=+crt-static' cargo build \
  --manifest-path rust/pin-cli/Cargo.toml --release --bins \
  --target x86_64-unknown-linux-musl
python3 rust/pin-cli/tests/inspect_static.py rust/pin-cli/target/x86_64-unknown-linux-musl/release
```

Windows cross-builds used the official checksum-verified Zig 0.17.1 Windows
toolchain for ring/zstd C objects (`zig cc -target x86_64-linux-musl`, `zig ar`),
`CRATE_CC_NO_DEFAULTS=1`, `CFLAGS_x86_64_unknown_linux_musl='-O3 -fPIC'`, and Rust's
bundled `rust-lld.exe` as `CARGO_TARGET_X86_64_UNKNOWN_LINUX_MUSL_LINKER` with
`RUSTFLAGS='-C target-feature=+crt-static -C linker-flavor=ld.lld'`. The wrapper
scripts live outside the SDK. Zig's compiler driver added duplicate startup code
when used as the final linker; the successful build uses rust-lld directly.

Run `cargo test --manifest-path rust/pin-cli/Cargo.toml`, then the `parity_*.py`
and `smoke_publish.py` programs under `rust/pin-cli/tests`. Python, Pillow and
zstandard are test/reference dependencies only. Harnesses use temporary files,
isolated configs and loopback servers with fake tokens. The ctl/pub/package/
project/artifact harnesses accept `--binary PATH` for checking release artifacts.
`parity_artifacts.py --sd-image` additionally compares two 528 MiB disk-image
files; it does not open a physical drive. No harness publishes to a real store or
changes a console.

Shader parity uses the shipped capture files and mutated copies. It validates
uniform formulas, QPU disassembly, texture/sampler addresses, shader records and
XML field decoding without taking a new GPU capture.
