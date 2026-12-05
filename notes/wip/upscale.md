# WIP: temporal anti-aliasing and upscaling (branch next/upscale, worktree sly2-worktrees\upscale, from main 8cd7f3b)

**Status: in progress**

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

## Next
- Implement jitter + TAA pass + MV prep; env PS2_TAA; in-run A/B bit.
- Measure; settings / menu; notes/taa.md; gates.

## Findings / traps
- The MV pass leaves exact draws (sky, outlines, particles) at 0: outline pixels of a moving character get no motion
  (their Z is in front of the mesh: the GEQUAL MV draw fails) -> needs dilation / camera fallback.
