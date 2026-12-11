# Public API index

The headers below are the reference for signatures, units, ownership, permissions and return values. Use the SDK wrappers when available; check the extension version and size before invoking optional calls. All are under include/pinstant.

| Header | Purpose |
|---|---|
| [pin.h](../include/pinstant/pin.h) | Core app/runtime entry, game loop, framebuffer and convenience functions |
| [pin_aac.h](../include/pinstant/pin_aac.h) | AAC decoder helpers |
| [pin_abi.h](../include/pinstant/pin_abi.h) | Canonical kernel ABI table, data layouts and error constants |
| [pin_audio.h](../include/pinstant/pin_audio.h) | Audio sounds, streams, voices and mixer controls |
| [pin_auto_update.h](../include/pinstant/pin_auto_update.h) | Shell auto-update helpers |
| [pin_context_tab.h](../include/pinstant/pin_context_tab.h) | App-owned mini-dashboard tab and contextual controls |
| [pin_debug_nav.h](../include/pinstant/pin_debug_nav.h) | Development navigation and debug routes |
| [pin_engine.h](../include/pinstant/pin_engine.h) | Engine-run game lifecycle |
| [pin_gfx.h](../include/pinstant/pin_gfx.h) | Graphics and display helpers |
| [pin_http.h](../include/pinstant/pin_http.h) | HTTP/HTTPS client |
| [pin_input.h](../include/pinstant/pin_input.h) | Assigned player input and device state |
| [pin_lifecycle.h](../include/pinstant/pin_lifecycle.h) | Lifecycle / quit and suspension |
| [pin_loading_job.h](../include/pinstant/pin_loading_job.h) | Loading jobs and progress |
| [pin_media.h](../include/pinstant/pin_media.h) | Media session control |
| [pin_micro.h](../include/pinstant/pin_micro.h) | Microapp integration |
| [pin_native_ui.h](../include/pinstant/pin_native_ui.h) | Kernel-rendered native UI |
| [pin_pointer.h](../include/pinstant/pin_pointer.h) | System cursor control |
| [pin_save.h](../include/pinstant/pin_save.h) | Save APIs |
| [pin_shell.h](../include/pinstant/pin_shell.h) | Shell service interface |
| [pin_shell_cloud.h](../include/pinstant/pin_shell_cloud.h) | Shell cloud-save helpers |
| [pin_storage.h](../include/pinstant/pin_storage.h) | Storage migration helpers |
| [pin_thread_libc.h](../include/pinstant/pin_thread_libc.h) | Thread library integration |
| [pin_thread_sync.h](../include/pinstant/pin_thread_sync.h) | Thread synchronization |
| [pin_threads.h](../include/pinstant/pin_threads.h) | Optional application worker extension |
| [pin_v3d_platform.h](../include/pinstant/pin_v3d_platform.h) | Optional V3D platform extension |
| [pin_version.h](../include/pinstant/pin_version.h) | SDK release version |
| [pin_vinput.h](../include/pinstant/pin_vinput.h) | Virtual input interface |
| [pin_vulkan.h](../include/pinstant/pin_vulkan.h) | Experimental Vulkan integration |
| [pinsys.h](../include/pinstant/pinsys.h) | System and marketplace services for shells |
| [pinui.h](../include/pinstant/pinui.h) | UI helpers |

## Common tasks

- [Input](input.md): call pin_input_update once per frame; pin_player_count counts unique connected assigned players, and player numbers are 1–8. Older zero-based pad APIs combine devices assigned to that player.
- [Native UI](native-ui.md) and [contextual tabs](contextual-tabs.md): let the OS render shared controls and modal choices.
- [Audio](audio-groups.md), [graphics](graphics-pgl.md), [video](yuv-planes.md), [storage and saves](files-and-saves.md).
- [Kernel ABI catalog](abi-catalog.md), [optional threading](threads-experimental.md), [V3D extension](v3d-platform.md).
- [Build, validate and package](getting-started.md).
