# Vulkan library

`aarch64/libpinvulkan.a.zst` is the Vulkan driver the SDK ships:
Mesa V3DV and the Pinstant adapters, linked into one static library for
`aarch64-none-elf` (Raspberry Pi 4 / 400). Guide: [docs/vulkan.md](../../docs/vulkan.md).

| | |
|---|---|
| Stored as | zstd, in plain git (about 2.6 MB; 16.1 MB unpacked) |
| Unpacked to | `lib/aarch64/libpinvulkan.a`, by `pin build`, on first use |
| Described by | `provenance.json` |
| Licences | `runtime/libpinvulkan/MESA-LICENSE.rst` |

There is no host (x86_64) library: host tests use mocks.

## What `pin` does with it

A project with `"libs": ["pinvulkan"]` makes `pin build` unpack the library
and check its SHA-256 against `provenance.json`. If
`lib/aarch64/libpinvulkan.a` is already there and is a different build (the
native Vulkan repository installs its own), `pin` keeps it and says so. Delete
that file to go back to the shipped library. `pin doctor` shows which is in use.

## Checking it

```sh
python tests/tools/test_vulkan_prebuilt.py
```

This checks that the compressed file and the unpacked library match the
recorded hashes, and that the headers, the notices and
`runtime/libpinvulkan/platform.c` in this SDK are the ones the library was
built with.

## Rebuilding it

The library is built in the native Vulkan repository (`kni-pinstant`), which
holds the Mesa pin, the patches and the adapters:

```sh
python tools/build_v3dv.py --profile pinstant-native --arch aarch64   # Mesa objects (Linux or WSL)
python tools/link_native_mesa.py --library                             # the library, headers and notices
python tools/export_sdk_vulkan.py --sdk <this SDK> --version <new version>
python tools/export_sdk_vulkan.py --sdk <this SDK> --check
```

The export refuses to run unless the library, the Mesa commit, the patch set
and every adapter source still match the native repository's build record. An
unchanged rebuild produces the same bytes. Give every exported library a new
version, and never edit the files here by hand. (`0.1.0` is the one exception
to "new library, new version": it relabels the unchanged `0.1.0-preview.2`
library when Vulkan left preview, and `provenance.json` says so in `note`.)
