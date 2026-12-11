# Glowing lines - attribution

| | |
|---|---|
| Name | Glowing lines |
| Author | Zanhu |
| URL | https://www.shadertoy.com/view/MlByzw |
| Published | 2017-10-13 (from `info.date_published`) |
| Description (page) | "Testing particles in shadertoy with simple lines that accumulate color to a buffer. Mouse click clears the accumulation." |
| Fork of | none |
| AI disclosure (`info.ai_disclosure`) | 0 |
| Retrieved | 2026-12-09, from the site's own shader-definition endpoint in the user's browser, saved as `shadertoy-MlByzw.json` (10,214 bytes, SHA-256 `614368d23ecb9d50a6e4a69ac53744eb65299d62a868b82a893b9a45655a2d61`, unmodified) |
| Confidence class (SHORTLIST.md section 1) | A |
| Licence to use | MIT |

## Licence

**Page label:** (MIT). The page label was read from the definition's `info.license` field (10). Value 10 was seen rendered as `(MIT)` on the page of MdXyzX on 2026-12-09 and of tsKXR3 earlier the same day; this shader's own page was not opened.

**Source header:** Every pass (`image.glsl`, `buf-a.glsl`, `buf-b.glsl`) starts with:

```
// The MIT License
// Copyright © 2017 Daniel Forsberg
// Permission is hereby granted, free of charge, ... (the full MIT permission text, on one line)
```

**Finding:** Page label and the author's own header agree: **MIT**, with the full text in the source. No contradiction.

## Stock inputs

Buf A channel 1 is a Shadertoy stock noise texture (`/media/a/f735bee5...1cfb.png`, mipmap/repeat), read with `texelFetch` on the first 10 frames to seed the particles. **Not downloaded**: the engine substitutes its own `noise-rgba-256`, so the starting positions differ from the site.

## Files here

| File | What |
|---|---|
| `shadertoy-MlByzw.json` | The definition exactly as downloaded (untrusted data; parse as JSON only) |
| `image.glsl` | image pass "Image" |
| `buf-a.glsl` | buffer pass "Buf A" |
| `buf-b.glsl` | buffer pass "Buf B" |
| `passes.json` | Pass graph: per pass its inputs (channel, source pass, filter, wrap, vflip, srgb, internal) and outputs, plus the definition's `info` block |

Line endings were normalised to LF when unpacking; nothing else was changed.
Shadertoy executes passes in the order Buffer A, B, C, D, Cubemap, Image, whatever the order in the JSON.
