# WIP: temporal anti-aliasing and upscaling (branch next/upscale, worktree sly2-worktrees\upscale, from main 8cd7f3b)

**Status: complete** (2026-12-07; write-up and numbers: notes/taa.md)

**Goal**: our own TAA for modern frames (jitter, reprojection with the motion vectors, clamping, disocclusion,
sharpening, outlines crisp, HUD excluded, Reimagined histories stable) as an Options choice; temporal upscaling at render
scale < 100 %; evaluate FSR 2/3 / DLSS / XeSS (no download). Owner: very sensitive to flicker and smearing.

## Setup
- git / clang: dot-source C:\Users\tanih\Projects\sly2-decomp\scripts\env.ps1 (the worktree's tools\ is empty).
- build: `& C:\Users\tanih\Projects\sly2-decomp\.venv\Scripts\python.exe scripts\build_game.py --release --out <wt>\build\<name>`.
- build\base = this branch's start (main 8cd7f3b) built unchanged (baseline).

## Done
- Read the notes and the MFT / light / reim code paths.

## Design (decided)
- Where: after the resolve point's post pass (light_post / reim_post), before phase B (HUD): the HUD is never in the
  history. Picture alpha (GS alpha) is kept (RGB write mask).
- Jitter: phase A of modern frames only (mft.hlsl VS + PS GS-position conversions; R2 through its viewport). Grid / exact
  path untouched.
- Reimagined histories: their picture -> NDC mappings (rndc, light_proj view) take the jitter (content at p = scene at
  p - j), so their reprojection stays consistent.

- First version (d18ae81 + later): gpu_taa.h (jitter, camera from the frame's entries, MV pass skipping entries that
  move with the camera, prep / dilate / resolve / sharpen passes in shaders/taa.hlsl), mft.hlsl m_jit, r2 viewport
  jitter, light_proj / reim rndc jitter, reim CAS off while TAA sharpens; R8P_TAA = 65536, PR_TAA "taa".
- Settings graphics.taa (off default, not in presets yet), gfx.c -> gpu_taa_config, menu row "Temporal anti-aliasing".
- Tools: scripts\taa_measure.ps1 (ab / dump on the stability paths), scripts\taa_compare.c (error vs a supersampled
  reference, ghost energy).

## Status 2026-12-07
- main 0003e21 merged (5549a71); dilation folded into the resolve (b3ba7cd); gpu_diff_all 28/28, m9_exact identical,
  run_tests 16/16, menu 477 on the merged code (before b3ba7cd).
- A/B batch 2 (TAA on, phase 24 / skip 8): orbit flicker per motion ~1.0-1.16x MSAA 2x (no gain), trees 0.76-0.91x;
  detail (|Laplacian|) halved (7.2 -> 3.3): too soft. taa-stats > 32 luma on 0.04-0.12 % of pixels (0.1-0.8 % on movers).
  Cost B - A +0.9..1.4 ms on a loaded GPU (A 8.4-14 ms).
- Next: tuning batch (scratchpad m3: phase 60 / skip 30; defaults vs DEJIT=0 + sharper / higher alpha), pick defaults,
  then cost A/B (100 %, PS2_TAA_SCALE=67 / 75, NOMSAA), final gates, notes results, report.

## Next
- Check pictures (bug fixed: SRVs refused while the same texture was still the RTV -> black).
- Measure (ab shimmer, compare vs 200 % reference, ghosting), tune; cost A/B with the lock; upscaling 67 / 75 %.
- Presets decision; notes/taa.md; FSR/DLSS evaluation; gates.

## Findings / traps
- Separate runs of the "deterministic" stability path are NOT picture-aligned at the pixel level (camera positions
  differ between runs, not by whole frames) - a supersampled reference from another run cannot be compared per pixel
  (taa_compare's error ~11 luma even for MSAA vs MSAA-like; its numbers meant nothing). Use the in-run A/B.
- SRVs of a texture still bound as RTV are silently refused (black output) - unbind the target after each pass.
- light_shots / hud_shots runs need -Seconds 500..900 on the shared machine (the dump window starts ~VBlank 6900).
- PowerShell Start-Job children die with the tool's shell: use run_in_background commands.
- A finished dump run keeps running until -Seconds: stop its exe once frames\ holds all pictures.
- The MV pass leaves exact draws (sky, outlines, particles) at 0: outline pixels of a moving character get no motion
  (their Z is in front of the mesh: the GEQUAL MV draw fails) -> needs dilation / camera fallback.
