# Vulkan

The SDK carries a Vulkan 1.x driver for the Raspberry Pi 4 / 400 GPU (V3D 4.2):
Mesa's V3DV, built as one static library, `libpinvulkan.a`. Your game links it
and talks to the GPU through the OS.

Vulkan was a preview until SDK 1.0.0-rc16. It is now a supported part of the
SDK: Vulkan packages are built, packaged and published like any other.
[What "supported" means](#what-supported-means) says exactly what that covers
and what it does not.

Two things to know before you start:

1. **It needs an OS with the Vulkan GPU interface.** The current release OS
   does not have it yet. On such an OS the game logs one line and exits
   (see [Running on an OS without Vulkan](#running-on-an-os-without-vulkan)).
2. **This GPU is small.** Read [Performance](#performance) before choosing
   Vulkan over OpenGL through pgl (`pin new --template 3d`), which stays the
   default and suits most games.

## Start a project

```sh
python tools/pin.py new com.example.vk --template 3d --graphics vulkan
cd vk
python ../tools/pin.py package
```

The starter (`src/main.c`, from `templates/vulkan/main.c`) creates an
instance, a surface, a device, a swapchain and a render pass, and shows a
slowly changing clear colour. It draws nothing else; add your pipelines to it.
C and C++ only: there is no Rust starter yet, and the native `pin` does not
build Vulkan projects yet (use `python tools/pin.py`, or `PIN_PY=1`).

An existing project turns Vulkan on with `"libs": ["pinvulkan"]` in the
`build` section of `pin.json`.

The first build unpacks the library from `prebuilt/pinvulkan/` into
`lib/aarch64/libpinvulkan.a` and checks its SHA-256. `pin doctor` shows which
library is in use. The game grows by about 7 MB.

## Using it

- Include `<pinstant/pin_vulkan.h>` and `<vulkan/vulkan.h>`. Define
  `VK_NO_PROTOTYPES` and look functions up with `vkGetInstanceProcAddr`, as
  the starter does. There is no loader and there are no layers.
- Enable `VK_KHR_surface` on the instance and `VK_KHR_swapchain` on the device.
- `pin_vk_create_surface(instance, width, height, &surface)` makes the one
  fullscreen surface. The OS scales it to the display. `pin_vk_resize_surface`
  changes its size and makes old swapchains `VK_ERROR_OUT_OF_DATE_KHR`.
- Call surface, acquire and present functions from the main thread.

### Present modes

| Mode | Behaviour |
|---|---|
| `VK_PRESENT_MODE_FIFO_KHR` | Always offered. Every frame is shown, in order; present waits for the display. 2 or 3 images. |
| `VK_PRESENT_MODE_MAILBOX_KHR` | Offered when the OS supports queued display commits. Present does not wait; at each vblank the newest finished frame is shown and older ones are dropped. The chain has 5 images whatever you ask for: read the count back with `vkGetSwapchainImagesKHR`. |

`VK_PRESENT_MODE_IMMEDIATE_KHR` is not offered: nothing tears. Ask
`vkGetPhysicalDeviceSurfacePresentModesKHR` rather than assuming MAILBOX.
Swapchain images are BGRA8 (UNORM or SRGB), identity transform, opaque, with
colour-attachment and transfer-source usage.

### Loading jobs

Creating pipelines compiles shaders on the console, which can take seconds.
Do it inside `pin_vk_run_setup(&desc, work, arg)` after creating the device:
the OS shows your hero art and a loading card, and the player can still go
Home. Report progress with `pin_vk_setup_progress` (0..1000, or -1 when you
cannot measure it), and check `pin_vk_setup_cancelled` between steps; return
`PIN_LOADING_CANCELLED` and free what you made if it is set. On an OS without
loading jobs `pin_vk_run_setup` returns `PIN_E_NOSYS`: do the work directly.

## Limits

- One fullscreen surface, one foreground game at a time.
- No timeline semaphores, no external memory or external sync, no WSI
  extensions other than surface and swapchain.
- The GPU runs one job of each kind at a time. `vkQueueSubmit` returns early,
  but work is not parallel on the GPU, and a full queue makes submit wait.
- Compute works, but compute and rendering run in order, never side by side.
- GPU memory is a fixed pool shared with the display (454 MB on the test OS).
  `VK_ERROR_OUT_OF_DEVICE_MEMORY` is a real outcome; free what you do not use.
- The driver is not conformance tested on Pinstant. It has run the ports and
  tests listed below, and nothing more is claimed.

## Performance

Measured on a Pi 400 at 1920x1080, on the development OS, December 2026:

| Workload | Result |
|---|---|
| Quake III `demo four` (Quake3e, MAILBOX) | 104.0 fps, three runs; GPU about 97.5% busy |
| OpenArena `q3ebench` / `demo088-test1` | 92.9 fps / 50.2 fps |
| vkQuake at 1920x1080 | 15.0 to 17.4 fps |
| vkQuake at 1280x720 | 21.6 to 27.9 fps |

What the numbers say about this GPU:

- **Full-screen passes are expensive.** vkQuake's render time was about
  37.5 ms per frame at 1080p and about 17 ms at 720p. Post-processing,
  several render passes per frame and heavy overdraw cost far more here than
  on a desktop GPU. Render at a lower resolution and let the OS scale it.
- **Compute passes are expensive.** vkQuake's compute work took 18.5 to
  28 ms per frame at either resolution, and it delays rendering because the
  two do not overlap. Avoid per-frame compute.
- A forward renderer with one pass and simple shaders (Quake III) runs well.

These are single-machine measurements of specific builds, not promises. They
were made with an earlier build of this driver (same Mesa commit, patches and
adapters; see [What "supported" means](#what-supported-means)).

On the same Pi 400 under Raspberry Pi OS with upstream Mesa at the same
commit, a matched build of vkQuake ran at 17.75 fps at 1920x1080: the same
bracket. Quake III was not measured there.

## Running on an OS without Vulkan

The driver checks the OS before it starts. If the OS lacks the GPU interface
the game logs one line and exits with status 1; it does not crash:

```
This app uses Vulkan (preview) but this Pinstant OS has no Vulkan GPU interface (needs threads ABI PTH1 minor 4). Update the OS.
```

Read it with `pinctl logs`. Optional features are discovered at run time and
simply not used when missing: MAILBOX, loading jobs, bin/render overlap,
chained binner lists and direct worker compute.

## Compatibility

The driver is **statically linked**. A shipped game keeps the driver it was
built with until you rebuild it. Driver fixes reach a game only through a
rebuild with a newer SDK.

That makes the interface between the driver and the OS a contract. These
parts are **frozen**: the OS keeps serving them, and they can only be added
to, never changed.

- The ordinary v1 ABI table: 151 function slots, 1224 bytes.
- The threads table `PTH1` and its prefixes (136, 144 and 152 bytes). New
  calls are appended; a caller checks the minor version, the size and the
  pointer.
- The V3D submit structures and flags, including
  `PIN_V3D_SUBMIT_CL_BIN_INDEPENDENT`.
- The V3D parameters `PIN_V3D_PARAM_POOL_SIZE` (0x1000), `POOL_USED`
  (0x1001), `UP` (0x1002), `SUPPORTS_BIN_OVERLAP` (0x1003) and
  `SUPPORTS_CHAINED_BCL` (0x1004).
- The display commit flags `PIN_COMMIT_WAIT`, `PIN_COMMIT_NOWAIT` and
  `PIN_COMMIT_POLL`, and `pin_display_info.commit_flags`.
- The loading-job table `LJB1`.

These **may still change** between SDK versions, with a changelog entry:

- the driver itself: its version, the Mesa revision, supported features and
  limits, performance;
- the `pin_vk_*` helper functions in `pin_vulkan.h` (additions; an existing
  function changes only with a new SDK version that says so);
- the manifest field `vulkan_driver`;
- the starter template and this guide.

Vulkan arrived with SDK **1.0.0-rc16** as a preview and left preview within
rc16, before rc16 was released. The driver has its own version (`0.1.0` now),
recorded in `prebuilt/pinvulkan/provenance.json` and in each package's
manifest as `vulkan_driver`; it changes whenever the shipped library changes.
Driver `0.1.0` is byte for byte the library that was `0.1.0-preview.2`.

A project created with this SDK gets `"sdk_min": "1.0.0-rc16"`. A console
updates an installed package to such a version only if its dashboard was
built with SDK rc16 or later; a first install is not checked against
`sdk_min`. See [versioning.md](versioning.md).

## What "supported" means

- **Hardware:** Raspberry Pi 4 and Pi 400 (V3D 4.2). Tested on a Pi 400 only.
- **Tools:** `pin new --template 3d --graphics vulkan`, `pin build`,
  `pin package`, `pin run` and `pin publish` treat a Vulkan project like any
  other. Packages no longer carry `"preview": ["vulkan"]`; a package built
  while Vulkan was a preview still has it, and `pinpub publish` accepts it.
- **Run on a console with driver `0.1.0`** (2026-12-09, Pi 400, Vulkan OS):
  the blend test (5 cases, 40,960 pixels, no mismatch), the compute test
  (17 cases, 32 dispatches), the starter from `pin new` (60 fps, exits with
  status 0) and the Pipes screensaver built with this SDK (60 fps, pauses
  under the system overlay and resumes).
- **Measured with the earlier driver build only:** every figure under
  [Performance](#performance). Driver `0.1.0` has the same Mesa commit,
  patches and adapter sources; compared object by object it differs in the
  build identifier string and in the wording of the start-up messages. The
  Quake III and vkQuake builds that use `0.1.0` have not been run on a
  console.

Known limits and open points:

- **The release OS does not have the Vulkan GPU interface yet.** A Vulkan game
  published today starts only on a console running the Vulkan OS; elsewhere
  it logs the line below and exits. A store does not check this.
- **The GPU submit interface has no written long-term compatibility promise
  beyond the frozen list above, and the kernel's submit and command checker
  has not had a security review.** These were the conditions written for
  leaving preview; Vulkan left preview by the owner's decision before they
  were met.
- **Suspend and snapshot of a Vulkan game are untested.** Use
  `"suspend": "none"` in the manifest, as the test programs do.
- **The start-up messages still say "Vulkan (preview)".** Driver `0.1.0` is
  the unchanged preview.2 library; the wording changes with the next driver
  build.
- **vkQuake launches fall into two speeds** (about 15 and about 17 fps at
  1080p) depending on how often its lightmap compute job runs. The cause is
  not known. The Linux run above showed only the faster one in 8 launches.
- **vkQuake does not resume at once when the system overlay closes**: it
  waits about as long as the overlay was open. Cause not known. Pipes resumes
  at once.
- Not conformance tested (see [Limits](#limits)).
- No Rust starter; the native `pin` does not build Vulkan projects yet.

## Previews

The preview mechanism stays in the tools for future features
([versioning.md](versioning.md#previews)): a package whose manifest has a
non-empty `preview` list is refused by `pin publish` and `pinpub publish`.
No SDK feature is a preview now.

## Where the library comes from

`prebuilt/pinvulkan/` holds the compressed library and `provenance.json`: the
Mesa commit, the hash of the patch set, the hash of every adapter source, and
the SHA-256 of the library. See [its README](../prebuilt/pinvulkan/README.md)
for how it is built and checked. Licence texts are in
`runtime/libpinvulkan/MESA-LICENSE.rst`; `pin build` copies them into every
Vulkan package as `licenses/mesa-vulkan.txt`.
