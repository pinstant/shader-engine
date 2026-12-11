# Pinstant SDK documentation

**Current version: 1.0.0-rc17** (ABI v1.0). The SDK is independently usable on a development PC. It owns the public ABI, runtime libraries, packaging tools, samples and developer documentation; it does not contain the kernel or the official dashboard.

## Start here

1. [Getting started](getting-started.md): install LLVM, Python and the package tooling, create/build/package an app.
2. [Architecture](architecture.md): ELF loader, static runtime, permissions and lifecycle.
3. [API index](api-index.md) and [ABI catalog](abi-catalog.md): exact headers, signatures and available interfaces.
4. [Packaging](packaging.md) and [publishing](publishing.md): validate manifests, licenses, media and release channels.
5. [Versioning](versioning.md): compatibility and feature detection.

## Development workflow

Use a normal C or C++ project with a pin.json manifest, or follow the Rust guide. Run pin doctor, pin build and pin package. The tools validate the AArch64 static PIE and stage a distributable tar.zst. Do not include proprietary ROMs or credentials in a package. Use the dev channel for testing, and use explicit ABI size/extension checks when targeting older firmware.

The dashboard is a separate shell application; ordinary SDK apps do not depend on it. The native UI and contextual mini-dashboard interfaces are kernel-rendered and can follow the current system style, unlike application-specific rendering code linked into binaries.

## Guides and reference

- [ABI overview](abi-reference.md)
- [Runtime architecture](architecture.md)
- [Audio groups and volumes](audio-groups.md)
- [Automatic application updates](auto-game-updates.md)
- [Contextual mini-dashboard tabs](contextual-tabs.md)
- [Live view for shells: stills of suspended games, the frozen game's picture](live-view.md)
- [Files, saves and suspend data](files-and-saves.md)
- [Agent development workflow](for-ai-agents.md)
- [Game development handover](game-dev-handover.md)
- [Install and create an app](getting-started.md)
- [OpenGL subset / graphics](graphics-pgl.md)
- [Vulkan](vulkan.md)
- [Verified HTTPS](https.md)
- [Input and eight assigned players](input.md)
- [Library architecture](libraries-design.md)
- [Libraries](libraries.md)
- [The shared Lua runtime](lua-runtime.md)
- [Store bridges](store-bridge.md)
- [Build a shell](making-a-shell.md)
- [Build an emulation engine](making-an-engine.md)
- [Package a shader as a screensaver](shader-savers.md)
- [Marketplace API](marketplace-api.md)
- [Native command launchers](native-launchers.md)
- [PowerShell launcher](native-powershell.md)
- [Native tooling](native-tools.md)
- [OS-rendered native UI and text entry](native-ui.md)
- [New app checklist](new-app-handover.md)
- [App packaging and manifests](packaging.md)
- [Port existing applications](porting-guide.md)
- [Store publishing](publishing.md)
- [Remote development tooling](remote-tools.md)
- [Rust integration](rust.md)
- [Sideload-to-store updates](sideload-update.md)
- [Storage migration](storage-migration.md)
- [Thread-safe libc](thread-libc.md)
- [Experimental multicore workers](threads-experimental.md)
- [V3D platform extension](v3d-platform.md)
- [ABI and SDK versioning](versioning.md)
- [YUV video planes](yuv-planes.md)

## Historical release / migration notes

- [rebuild-apps-2026-12-06](rebuild-apps-2026-12-06.md)
- [rebuild-sdk-apps-rc15-2026-12-06](rebuild-sdk-apps-rc15-2026-12-06.md)
- [store-migration-backup](store-migration-backup.md)
