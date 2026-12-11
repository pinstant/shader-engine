# Cheap 2d Starfield - attribution

| | |
|---|---|
| Name | Cheap 2d Starfield |
| Author | spalmer |
| URL | https://www.shadertoy.com/view/4XdXWS |
| Published | 2024-06-27 (from `info.date_published`) |
| Description (page) | "like [url=X33SDB]Expensive 2d starfield[/url] by multiphonic, but without any buffer state" |
| Fork of | none |
| AI disclosure (`info.ai_disclosure`) | 0 |
| Retrieved | 2026-12-09, from the site's own shader-definition endpoint in the user's browser, saved as `shadertoy-4XdXWS.json` (1,044 bytes, SHA-256 `9037886c4e1345f9bef8f0ee4e8ba126a677d177f6e337228a10fa7010f4374c`, unmodified) |
| Confidence class (SHORTLIST.md section 1) | A |
| Licence to use | CC0-1.0 |

## Licence

**Page label:** (CC0-1.0), seen on the shader's page on 2026-12-09 (tooltip: "Creative Commons Zero v1.0 Universal"); `info.license` = 1

**Source header:** `image.glsl` lines 1-5:

```
// http://shadertoy.com/view/4XdXWS
// by spalmer
// CC0 1.0 Universal (CC0 1.0)
// To the extent possible under law, the author has waived all copyright and related or neighboring rights to this work.
// http://creativecommons.org/publicdomain/zero/1.0
```

**Finding:** Page label and source header agree: **CC0 1.0**. No contradiction. No third-party code noted. The description says it is "like Expensive 2d starfield by multiphonic, but without any buffer state": an independent 6-line implementation of the same idea, not a fork (`parentid` is empty).

## Stock inputs

None.

## Files here

| File | What |
|---|---|
| `shadertoy-4XdXWS.json` | The definition exactly as downloaded (untrusted data; parse as JSON only) |
| `image.glsl` | image pass "Image" |
| `passes.json` | Pass graph: per pass its inputs (channel, source pass, filter, wrap, vflip, srgb, internal) and outputs, plus the definition's `info` block |

Line endings were normalised to LF when unpacking; nothing else was changed.
Shadertoy executes passes in the order Buffer A, B, C, D, Cubemap, Image, whatever the order in the JSON.
