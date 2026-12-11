# Multiscale MIP Fluid — attribution

| | |
|---|---|
| Name | Multiscale MIP Fluid |
| Author | cornusammonis (source header: "Cornus Ammonis") |
| URL | https://www.shadertoy.com/view/tsKXR3 |
| Published | 2019-11-24 (page: "Created by cornusammonis in 2019-11-24") |
| Description (page) | "A mipmap-based approach to multiscale fluid dynamics." |
| Retrieved | 2026-12-09, from the site's own shader-definition endpoint, saved as `shadertoy-tsKXR3.json` (34,854 bytes, unmodified) |

## Licence — CONFLICT, read before shipping

**What the page shows:** `(MIT)` next to the author and date. The definition's `info.license` field is `10`, which the site's licence table maps to MIT.

**What the source says:** the first lines of the Image pass (`image.glsl`, lines 1–4) are:

```
/* 
	Created by Cornus Ammonis (2019)
	Creative Commons Attribution-NonCommercial-ShareAlike 3.0 Unported License.
*/
```

That is a **non-commercial** licence stated by the author for the work itself. The MIT texts
that appear in the source are attached to third-party snippets inside `common.glsl`, not to
the shader as a whole:

- `common.glsl` line 162–164: "GGX from Noby's Goo shader https://www.shadertoy.com/view/lllBDM" followed by "MIT License: https://opensource.org/licenses/MIT"
- `common.glsl` line 205–207: "The MIT License / Copyright © 2017 Inigo Quilez" + the full MIT permission text (integer hash snippet)
- `common.glsl` also contains a section marked "Shane's bumpmapping section" with no licence stated for it (so Shadertoy's default applies to that snippet's origin).

The page-level licence field on Shadertoy is new relative to this 2019 shader, and across the
site it frequently reads "MIT" on shaders whose own header says CC BY-NC-SA but which embed an
MIT-licensed snippet (see `../SHORTLIST.md`, "Licence rule"). It is therefore **not safe to
treat this shader as MIT** on the strength of the page label alone. Until the author confirms,
treat it as **CC BY-NC-SA 3.0 Unported** (attribution, non-commercial, share-alike) with
MIT-licensed third-party parts.

## Files here

| File | What |
|---|---|
| `shadertoy-tsKXR3.json` | The definition exactly as downloaded (untrusted data; parse as JSON only) |
| `common.glsl` | Common block (prepended to every pass by Shadertoy) |
| `buffer-a.glsl` … `buffer-d.glsl` | Buffer passes A–D |
| `image.glsl` | Image (final) pass |
| `passes.json` | Pass graph: per pass its inputs (channel, source pass, filter, wrap, vflip, srgb, internal) and outputs, plus the definition's `info` block |

Line endings were normalised to LF when unpacking; nothing else was changed.
Shadertoy executes passes in the order Buffer A, B, C, D, Image (the JSON lists Image first).
