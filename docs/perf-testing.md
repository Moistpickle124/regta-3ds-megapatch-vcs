# Performance and jitter testing (perf/jitter-and-pacing)

## Builds
Every push to the fork builds `miami.3dsx` (VC), `re3.3dsx` and `relcs.3dsx` with
devkitARM r55 in GitHub Actions (`.github/workflows/build-3ds.yml`). Download the
`<game>-3dsx-<sha>` artifact from the run. The `baseline` branch is upstream plus
the workflow only, for before/after comparisons.

## Switches (empty files in the game's SD folder)
| File | Effect |
| --- | --- |
| `perf_log.on` | Writes one line per second to `perf_log.txt` in the same folder. |
| `legacy_pacing.on` | Restores the old per-camera frames and synchronous present (A/B test). |
| `no_nearclamp.on` | Turns off the 0.1 GPU near-plane clamp (A/B test for the black-world flash). |

Folders: `sdmc:/3ds/miami/` or `sdmc:/3ds/revc/` (VC, whichever holds the data), `sdmc:/3ds/re3/` (III), `sdmc:/3ds/relcs/` (LCS).

## perf_log.txt fields (per-frame averages over ~1 s)
- `fps`, `frame`, `max`, `late>36ms`: presented frame rate and pacing.
- `logic` (`game`, `audio`, `stream`, `skin`): CPU time in the game frame.
- `beginwait`: time in `C3D_FrameBegin` (vblank + waiting for the previous
  frame's GPU work). `end`: `C3D_FrameEnd`. `ppf`/`pace`: synchronous present
  waits (should be ~0 with the new pacing in mono).
- `gpu`, `c3dcpu`, `cmdbuf`: citro3d GPU time, CPU submission time, peak
  command-buffer use.
- `draws ...`, `verts`: per-frame draw calls by class and vertex count.
- `skinskip`: overflow peds skipped instead of torn. `nearclamp`: frames where
  the GPU near plane was raised to 0.1. `noworld`: top-screen frames that drew
  HUD but no world meshes; the first one each second also gets a `!` line with
  the camera's near/far/fog, position and active switches. `linfree`: free
  linear memory.

## Test spots
- VC: Ocean Drive on foot and driving; Starfish Island; Ocean Beach water while
  orbiting the camera.
- III: driving through Portland. LCS: driving (vehicle reflections).
Capture ~30 s at each with both pacing modes and keep the logs.

## What to look for
- Water, shadows, skidmarks, coronas and glass no longer swim as the camera
  moves (Im3D camera-relative fix).
- No torn or jumping ped triangles in crowds (skin buffer fix).
- Less distant z-fighting and decal flicker (near-plane clamp, decal bias).
- Possible side effects to report: geometry clipped when the camera is pressed
  against a wall (near plane 0.1), one-frame texture or mesh garbage after
  streaming (async present), audio changes (mixer moved to core 2), anything that
  `legacy_pacing.on` makes go away.
