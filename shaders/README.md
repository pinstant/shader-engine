# Shader content

Everything under `shaders/` is **content, not part of the engine**, and is not covered by the
engine's MIT licence. Each folder is one shader by its own author under its own licence: see the
folder's `LICENSE.txt`, `ATTRIBUTION.md` and the `license` block of its `shader.json`. The `src/`
files are the authors' sources, unchanged, with their headers (`SOURCES.json` records their
hashes; `host/check.py` compares). Pictures in a folder's `media/` are frames of that shader and
carry its licence.

| Folder | Author | Licence | Console package |
|---|---|---|---|
| `cheap-2d-starfield` | spalmer | CC0 1.0 | yes |
| `deformation-feedback` | Inigo Quilez | MIT | yes |
| `game-of-life` | Inigo Quilez | MIT | yes |
| `glowing-lines` | Zanhu (Daniel Forsberg) | MIT | yes |
| `infinite-chocolate` | rejp | CC0 1.0 | yes |
| `procedural-ocean` | afl_ext | MIT | yes |
| `cube-trails` | this project | MIT | yes (engine cubemap-pass example) |
| `volume-smoke` | this project | MIT | yes (engine volume-pass example) |
| `multiscale-mip-fluid` | Cornus Ammonis | **CC BY-NC-SA 3.0** | yes, free only, never priced |
| `liquid-chrome` | Pavlo Zhukov | **CC BY-NC-SA 4.0** | no: PC engine test only (too slow for the console) |
| `caustic-lbm` | davidar | MIT by page label only, **not confirmed** | no: PC engine test only |
| `flowmap-cyclone` | Gehtsiegarnixan | MIT stated, but part comes from a CC BY-NC-SA work: **not confirmed** | no: PC engine test only |

Non-commercial share-alike material (the two CC BY-NC-SA shaders, and whatever part of Flowmap
Cyclone turns out to be) may be copied and adapted for non-commercial purposes only, with credit
and under the same licence. Do not move it into an MIT-licensed tree. The three shaders marked
"PC engine test only" have `"availability": "engine-test"`: `pin shader package` refuses them.
