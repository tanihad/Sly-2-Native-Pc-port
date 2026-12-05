# WIP: smoother, more detailed characters in Reimagined (branch next/chars, worktree sly2-worktrees\chars, from main 51d47d9)

**Status: in progress**

**Goal**: (A) characters' faceted silhouettes smoothed on the GPU under Reimagined (tessellation with smooth normals,
cel outlines kept aligned, no cracks / swelling / shimmer; kill switch + Quality Low = off); (B) research only: is a
different AI model clearly better for character textures (no downloads).

## Done
- (start) git: C:\Users\tanih\Projects\sly2-decomp\tools\git\cmd\git.exe (dot-source the MAIN checkout's
  scripts\env.ps1: this worktree's tools\ is empty). Build: `& $ProjectPython scripts\build_game.py --release --out
  <wt>\build\rel` (~1.5 min incremental). build\gpu_shaders_base.h = main's compiled shaders (byte compare later).
- Data check (PS2_CHARS_DUMP=<dir>,<vblank>: skinned meshes + outline batches; scratchpad chd_an.py): the outline
  program's edge lists are EXACTLY the skinned meshes' triangles (669 / 669 etc.), the same rest positions bit for bit,
  so welded normals agree (0.00 deg). Characters: 80..1076 triangles, 6..539 positions; Phong bulge at edge middles
  median 0.65 % of the model's size (alpha 1), p90 1.4 %.
- Code (commit bd65292 + later): r2_mesh.c r2_mesh_smooth (welded area-weighted normals + weight in r2_vtx.pad, position
  table r2_smooth_find); shaders/r2_tess.hlsl (VS / HS / DS, Phong, exact corners, canonical edge evaluation, mask DS);
  r2gpu hull/domain support (r2g_tess_binds); r2_render.c tess pipelines (plain + pull families, game-lit mask);
  r2_outline.c curved silhouette lines (curve_prep / curve_keep / edge_line); r2_capture.c curve_set; gfx.c
  r2_tess_config by Quality; gpu_exec_mft.h mft_tess; R8P_TESS = 16384 (A/B); gpu_d3d11.c skips h/d shaders at the
  startup check. Diagnostics: PS2_CHARS_DUMP, PS2_REIM_TESS_DBG=1/2, chars.txt in PS2_TEX_DUMP's folder.

- Part B measured (build\partb\chars; scripts/char_tex_eval.py): the 19 character textures of the ep1 safehouse (Sly,
  Bentley, Murray: 32x16 .. 256x128) from a PS2_TEX_DUMP run; variants: the owner's own in-game x4plus images (his cache,
  read only, 17 matched: restore + clarity), raw x4plus, x4plus after the de-dither prefilter, raw anime 6B, 6B -> x4plus
  chain. Medians: game_x4 fid 38.9 dB sharp 2.37 ring 2.6 % noise 1.03; x4 38.2 / 1.58 / 0.6 / 0.65; x4 de-dither 34.8 /
  1.34 / 0.3 / 0.67; 6B 37.3 / 1.32 / 1.6 / 0.18; chain 34.5 / 1.62 / 1.8 / 0.64. Character art is flat cel paint with a
  few drawn lines; 6B flattens the paint grain (noise 0.18) and is softer with more halo at lines, prefilter / chain lose
  fidelity. Verdict: no new model needed (x4plus + the game's restore / clarity is the best on disk; the faceting is the
  geometry - part A).

## In progress
- Main (8cd7f3b: hdr, hudhd, charshadow, water) merged (7f99e78): conflicts in gfx.c, gpu_exec.c (R8P bits: R8P_TESS is
  now 65536, 16384 = hdr, 32768 = hudhd), r2_render.h, notes. Charshadow's per-frame map split (shadow_sel / shadow_lit)
  keeps characters' casters flat (sub-pixel in the map); the game-lit mask (sel 3) stays tessellated.
- Cost on a quiet GPU (before the merge, ep1 hub, Sly close, A/B, PS2_GPU_PROF=2): total 7.44 -> 8.22 ms: r2 +0.34 (PS
  invocations +0.8 %, primitives 84.5k -> 128k), ff-line +0.32 (outline lines 2.2k -> 7.1k), reim-smap +0.08. Over budget
  -> defaults made cheaper (High: tolerance 0.8 px, max factor 4; outline segments <= 3, tolerance 0.2 GS px). Re-measure.
- Merged tree: run_tests 16/16; shaders: main's 356 byte-identical + 5 new. Correctness gates running (scratchpad
  correct.ps1: units, gpu_diff_all, m9_exact, r2_sweep Faithful + Reimagined).

## Next
1. After correctness: timed gates under the lock (scratchpad gates.ps1 with all steps: cost, stability warm / cold,
   shadow gate -Runs 3, gfx_stress -Cold). If cost still > 0.4 ms: lower further (Medium-like factors on High).
2. Notes numbers (notes/reimagined.md "Smoother characters"), report.
## Findings / traps
- R2 vertices are final GS screen positions from VU-exact arithmetic (w = 1, noperspective); the outline lines are
  produced on the EE (r2_outline.c, the outline program in C) from separate winged-edge lists {a, v0, v1, b} and drawn
  by the GS path (thin: analytic lines with round caps, Z GREATER against the mesh). A curved mesh silhouette needs
  curved outlines from the same edge curve, else the line sits inside the fill / gets hidden by the Z test.
- gpu_d3d11.c creates every listed shader at start and fails the GPU renderer on an unknown profile: hull / domain
  shaders are skipped there (r2_render.c creates its own and goes without them).
- The PC is shared by ~7 game runs: a run reaches VBlank 4000 only after ~4-5 min; 150-200 s runs end too early.
- No numpy / PIL: scripts use ai_textures.py's pure-Python PNG reader / writer.
