# Flowmap Topical Cyclone - attribution

| | |
|---|---|
| Name | Flowmap Topical Cyclone |
| Author | gehtsiegarnixan |
| URL | https://www.shadertoy.com/view/fdKcWd |
| Published | 2022-06-21 (from `info.date_published`) |
| Description (page) | "This generates a flow map approximating a tropic cyclone. The one I used as reverence had a diameter of around 300km." |
| Fork of | `NdyyWy` ("Flowmap Donut") |
| AI disclosure (`info.ai_disclosure`) | 0 |
| Retrieved | 2026-12-09, from the site's own shader-definition endpoint in the user's browser, saved as `shadertoy-fdKcWd.json` (6,053 bytes, SHA-256 `5a282e5b4e7835c85c28a9d9ca17bec36c624c8fbc01608f26b300156678c006`, unmodified) |
| Confidence class (SHORTLIST.md section 1) | A (one third-party helper, see below) |
| Licence to use | MIT |

## Licence

**Page label:** (MIT). The page label was read from the definition's `info.license` field (10). Value 10 was seen rendered as `(MIT)` on the page of MdXyzX on 2026-12-09 and of tsKXR3 earlier the same day; this shader's own page was not opened.

**Source header:** `image.glsl` lines 1-3:

```
// The MIT License
// Copyright © 2022 Gehtsiegarnixan
// Permission is hereby granted, free of charge, ... (the full MIT permission text, on one line)
```

**Finding:** Page label and the author's own header agree: **MIT**, with the full text in the source. No contradiction on the shader itself. Two notes: (1) the header comment says "The quiver plot is from Reima (https://www.shadertoy.com/view/ls2GWG)": the arrow-drawing helpers come from another shader whose licence was not checked; (2) it is a fork (`parentid` `NdyyWy`, "Flowmap Donut"), by its name the same author's earlier shader, not checked.

## Stock inputs

None.

## Files here

| File | What |
|---|---|
| `shadertoy-fdKcWd.json` | The definition exactly as downloaded (untrusted data; parse as JSON only) |
| `image.glsl` | image pass "Image" |
| `passes.json` | Pass graph: per pass its inputs (channel, source pass, filter, wrap, vflip, srgb, internal) and outputs, plus the definition's `info` block |

Line endings were normalised to LF when unpacking; nothing else was changed.
Shadertoy executes passes in the order Buffer A, B, C, D, Cubemap, Image, whatever the order in the JSON.

## Follow-up, 2026-12-09

The credited quiver-plot source, https://www.shadertoy.com/view/ls2GWG ("2D Vector Field Quiver Plot", user reima; its header says "2D vector field visualization by Matthias Reitinger", based on a shader by Morgan McGuire), was opened on 2026-12-09. Its page label is **(CC-BY-NC-SA-4.0)** and its source states no licence. The functions `arrowTileCenterCoord` and `arrow` are present there under the same names. This shader's MIT statement therefore does not cover those functions without the consent of their authors: **status changed from confirmed to needs-author-confirmation, class X**. The package is marked `"availability": "engine-test"` and is not built for the console.
