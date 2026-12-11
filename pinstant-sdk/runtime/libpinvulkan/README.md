# Native Vulkan library

Developer guide: [docs/vulkan.md](../../docs/vulkan.md). The library ships in
[prebuilt/pinvulkan](../../prebuilt/pinvulkan/README.md); this file describes
how it works inside.

`libpinvulkan.a` contains the pinned Mesa V3DV driver and Pinstant runtime
adapters. The OS owns GPU buffers, command submission, fences, display planes
and teardown. The driver and shader compiler run in the application library.
The dashboard renderer is unchanged.

Use `"libs": ["pinvulkan"]` in pin.json: `pin build` unpacks the shipped
archive into `lib/aarch64/` and verifies it. The archive, the Khronos headers,
the notices and `platform.c` here come from the companion `kni-pinstant`
repository (`tools/link_native_mesa.py --library`, then
`tools/export_sdk_vulkan.py`); `platform.c` is compiled into the archive, so
change it there and export again, never here alone. Existing SDK applications
do not depend on this optional library.

PTH1 minor 4 supplies worker-safe CL admission and fence polling. The OS core
advances binning/rendering while the main context computes. Mesa's submission
worker waits for real hardware completion and then signals its captured binary
semaphore/fence payloads. Binary waits consume the old payload immediately,
permitting wrapper reuse while prior work is pending. Allocation and ordinary
ABI services still use explicit main dispatch.

The SDK startup hook initializes libc/thread/platform services before driver
constructors. Resolve Vulkan entrypoints with vkGetInstanceProcAddr.
`pin_vk_present` waits for a real Vulkan fence and presents a linear BGRA
allocation through the OS HVS service without a CPU readback or conversion.
Use two render targets; the old allocation can be reused after the next display
latch. Destroy/free displayed targets only after detaching or replacing them.

Enable VK_KHR_surface and call `pin_vk_create_surface(instance,width,height,&surface)`
on main, then use VK_KHR_swapchain normally. The native fullscreen profile
supports FIFO (and MAILBOX where the OS has queued display commits, with five
images), 2-3 BGRA8 UNORM/SRGB images, identity transform, opaque alpha and
color-attachment usage. Acquire reserves a free image and signals its fence or
semaphore; present consumes rendering waits and holds the old front until the
new HVS latch. `pin_vk_resize_surface` makes old chains OUT_OF_DATE. Logical
swapchain images are OPTIMAL with Mesa's internal raster scanout backing.
Surface, acquire and present operations run on main.

Run expensive initial pipeline creation with `pin_vk_run_setup` after main has
created the device. It runs a callback with native TLS on a joined worker while
main pumps OS services. The LJB1 extension owns progress, Home interaction and
cooperative cancellation. Use `pin_vk_setup_progress` with -1 for opaque work or
0..1000 for measured units, and check `pin_vk_setup_cancelled` at safe boundaries.
Return `PIN_LOADING_CANCELLED` and clean partial resources on cancellation.
A Vulkan call already running is allowed to finish. Firmware without LJB1
returns `PIN_E_NOSYS`, allowing a bounded legacy fallback. The compiler remains
in the app; this does not add a kernel compiler or forcibly interrupt Vulkan.
The OS displays fullscreen game hero art and a top-left wordmark until the first
frame latches; the loading card appears at bottom right after 150 ms.

See the companion repository's
graphics/NATIVE-WSI.md and games/arfminesweeper/README.md for implementation,
build instructions, input integration and acceptance evidence.

This is an incomplete Vulkan implementation: timeline semaphores, other WSI extensions
and external synchronization are unavailable. Compute runs in order with
rendering, never beside it. GPU execution is serial even
though vkQueueSubmit is asynchronous; queue capacity can impose backpressure.
The OS currently permits one foreground worker session at a time; a
dashboard that itself owns such a session cannot yet nest a second session.
The existing pgl Pipes remains available. Native applications still require
hardware acceptance before release; host rendering alone does not prove scanout.
