# Falling Into Infinite Chocolate - attribution

| | |
|---|---|
| Name | Falling Into Infinite Chocolate |
| Author | rejp |
| URL | https://www.shadertoy.com/view/scj3zd |
| Published | 2026-03-26 (from `info.date_published`) |
| Description (page) | "Something delicious, just in time for Easter." |
| Fork of | none |
| AI disclosure (`info.ai_disclosure`) | 2 |
| Retrieved | 2026-12-09, from the site's own shader-definition endpoint in the user's browser, saved as `shadertoy-scj3zd.json` (3,577 bytes, SHA-256 `a13110bac62a1875a7853cbc22dfe4db7addc01d9a75661d4224ae50b4e6bdf7`, unmodified) |
| Confidence class (SHORTLIST.md section 1) | A |
| Licence to use | CC0-1.0 |

## Licence

**Page label:** (CC0-1.0), seen on the shader's page on 2026-12-09 (tooltip: "Creative Commons Zero v1.0 Universal"); `info.license` = 1

**Source header:** `image.glsl` line 1:

```
// CC0 - Happy Easter
```

**Finding:** Page label and source header agree: **CC0**. No contradiction. The header does not give the CC0 version; the page label says 1.0. **AI disclosure:** `info.ai_disclosure` = 2, and the header comment says the shader began as AI-generated terrain code that the author then reworked by hand. Allowed by the user's decision, no special flag.

## Stock inputs

None.

## Files here

| File | What |
|---|---|
| `shadertoy-scj3zd.json` | The definition exactly as downloaded (untrusted data; parse as JSON only) |
| `image.glsl` | image pass "Image" |
| `passes.json` | Pass graph: per pass its inputs (channel, source pass, filter, wrap, vflip, srgb, internal) and outputs, plus the definition's `info` block |

Line endings were normalised to LF when unpacking; nothing else was changed.
Shadertoy executes passes in the order Buffer A, B, C, D, Cubemap, Image, whatever the order in the JSON.
