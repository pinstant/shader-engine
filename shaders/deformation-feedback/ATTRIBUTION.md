# Deformation Feedback - attribution

| | |
|---|---|
| Name | Deformation Feedback |
| Author | iq |
| URL | https://www.shadertoy.com/view/Xdd3DB |
| Published | 2016-01-05 (from `info.date_published`) |
| Description (page) | "The old-school effect from the PC demos of the 90s [url]http://iquilezles.org/articles/feedbackfx/feedbackfx.htm[/url]" |
| Fork of | none |
| AI disclosure (`info.ai_disclosure`) | 0 |
| Retrieved | 2026-12-09, from the site's own shader-definition endpoint in the user's browser, saved as `shadertoy-Xdd3DB.json` (2,941 bytes, SHA-256 `0c0f7689efad9034796e4f4be4c1ae61106f8582a1b9e55e88af1ff572b5a5c6`, unmodified) |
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

**Finding:** Page label and the author's own header agree: **MIT**. No contradiction. The source names the licence and the copyright holder but does not carry the MIT permission text; the package ships the standard MIT text with that copyright line.

## Stock inputs

Buffer A channel 1 is a Shadertoy stock texture (`/media/a/1f7dca9c...99db.jpg`, mipmap/repeat). **Not downloaded** and not redistributable as far as is known: the engine substitutes its own `texture-abstract`. Which stock picture that file is was not verified, so the look will differ from the site.

## Files here

| File | What |
|---|---|
| `shadertoy-Xdd3DB.json` | The definition exactly as downloaded (untrusted data; parse as JSON only) |
| `image.glsl` | image pass "Image" |
| `buffer-a.glsl` | buffer pass "Buffer A" |
| `passes.json` | Pass graph: per pass its inputs (channel, source pass, filter, wrap, vflip, srgb, internal) and outputs, plus the definition's `info` block |

Line endings were normalised to LF when unpacking; nothing else was changed.
Shadertoy executes passes in the order Buffer A, B, C, D, Cubemap, Image, whatever the order in the JSON.
