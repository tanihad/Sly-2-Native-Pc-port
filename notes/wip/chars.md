# WIP: smoother, more detailed characters in Reimagined (branch next/chars, worktree sly2-worktrees\chars, from main 51d47d9)

**Status: in progress**

**Goal**: (A) characters' faceted silhouettes smoothed on the GPU under Reimagined (tessellation with smooth normals,
cel outlines kept aligned, no cracks / swelling / shimmer; kill switch + Quality Low = off); (B) research only: is a
different AI model clearly better for character textures (no downloads).

## Done
- (start) git: C:\Users\tanih\Projects\sly2-decomp\tools\git\cmd\git.exe (dot-source the MAIN checkout's
  scripts\env.ps1: this worktree's tools\ is empty). Build: `& $ProjectPython scripts\build_game.py --release --out
  <wt>\build\rel`.

## In progress
- Design (below), baseline build.

## Next
1. Data check: outline batches' vertices vs the render meshes' vertices (same surface? positions shared?).
2. Mesh side: smooth normals per welded position (+ crease factor) in r2_vtx.pad at decode; r2_tess.hlsl (HS/DS
   Phong tessellation of skinned sub-batches); r2gpu hull/domain support; pipelines under Reimagined only.
3. Outline side: r2_outline.c curved silhouette segments (same Phong edge curve) under Reimagined only.
4. Switch PS2_REIM_TESS, Quality Low off; gates; notes "Smoother characters"; part B evaluation.

## Findings / traps
- R2 vertices are final GS screen positions from VU-exact arithmetic (w = 1, noperspective); the outline lines are
  produced on the EE (r2_outline.c, the outline program in C) from separate winged-edge lists {a, v0, v1, b} and drawn
  by the GS path (thin: analytic lines with round caps, Z GREATER against the mesh). A curved mesh silhouette needs
  curved outlines from the same edge curve, else the line sits inside the fill / gets hidden by the Z test.
