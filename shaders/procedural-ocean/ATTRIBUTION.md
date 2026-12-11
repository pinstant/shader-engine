# Very fast procedural ocean - attribution

| | |
|---|---|
| Name | Very fast procedural ocean |
| Author | afl_ext |
| URL | https://www.shadertoy.com/view/MdXyzX |
| Published | 2017-03-09 (from `info.date_published`) |
| Description (page) | "It's fast because it doesn't use noise but rather sin waves" |
| Fork of | none |
| AI disclosure (`info.ai_disclosure`) | 0 |
| Retrieved | 2026-12-09, from the site's own shader-definition endpoint in the user's browser, saved as `shadertoy-MdXyzX.json` (9,794 bytes, SHA-256 `44e0a9dfd2bb1489b15395366e3c5f53c721007663a374aecbc570d9c676ec5d`, unmodified) |
| Confidence class (SHORTLIST.md section 1) | A |
| Licence to use | MIT |

## Licence

**Page label:** (MIT), seen on the shader's page on 2026-12-09; `info.license` = 10

**Source header:** `image.glsl` lines 1-2:

```
// afl_ext 2017-2024
// MIT License
```

**Finding:** Page label and the author's own header agree: **MIT**. No contradiction. The permission text itself is not in the source; the package ships the standard MIT text with "Copyright (c) 2017-2024 afl_ext".

## Stock inputs

None.

## Files here

| File | What |
|---|---|
| `shadertoy-MdXyzX.json` | The definition exactly as downloaded (untrusted data; parse as JSON only) |
| `image.glsl` | image pass "Image" |
| `passes.json` | Pass graph: per pass its inputs (channel, source pass, filter, wrap, vflip, srgb, internal) and outputs, plus the definition's `info` block |

Line endings were normalised to LF when unpacking; nothing else was changed.
Shadertoy executes passes in the order Buffer A, B, C, D, Cubemap, Image, whatever the order in the JSON.
