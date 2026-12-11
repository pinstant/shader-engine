# GameOfLife - attribution

| | |
|---|---|
| Name | GameOfLife |
| Author | iq |
| URL | https://www.shadertoy.com/view/XstGRf |
| Published | 2016-01-02 (from `info.date_published`) |
| Description (page) | "Conway's Game of Life [url]https://iquilezles.org/articles/gameoflife[/url]. Buffer A contains the world and it reads/writes to itself to perform the simulation. I implemented 3 variants" |
| Fork of | none |
| AI disclosure (`info.ai_disclosure`) | 0 |
| Retrieved | 2026-12-09, from the site's own shader-definition endpoint in the user's browser, saved as `shadertoy-XstGRf.json` (3,960 bytes, SHA-256 `6a95519fd230a1b4cf4153d96c431e24c262283c26cbe734596bbf2850e2aee2`, unmodified) |
| Confidence class (SHORTLIST.md section 1) | A |
| Licence to use | MIT |

## Licence

**Page label:** (MIT). The page label was read from the definition's `info.license` field (10). Value 10 was seen rendered as `(MIT)` on the page of MdXyzX on 2026-12-09 and of tsKXR3 earlier the same day; this shader's own page was not opened.

**Source header:** `image.glsl` lines 1-4:

```
// The MIT License
// Copyright © 2016 Inigo Quilez
// https://www.youtube.com/@InigoQuilez
// https://iquilezles.org
```

`buffer-a.glsl` has no licence line of its own (same author, same shader).

**Finding:** Page label and the author's own header agree: **MIT**. No contradiction. As with the other iq shader, the permission text itself is not in the source; the package ships the standard MIT text.

## Stock inputs

None (Buffer A reads itself).

## Files here

| File | What |
|---|---|
| `shadertoy-XstGRf.json` | The definition exactly as downloaded (untrusted data; parse as JSON only) |
| `image.glsl` | image pass "Image" |
| `buffer-a.glsl` | buffer pass "Buffer A" |
| `passes.json` | Pass graph: per pass its inputs (channel, source pass, filter, wrap, vflip, srgb, internal) and outputs, plus the definition's `info` block |

Line endings were normalised to LF when unpacking; nothing else was changed.
Shadertoy executes passes in the order Buffer A, B, C, D, Cubemap, Image, whatever the order in the JSON.
