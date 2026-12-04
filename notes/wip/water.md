# WIP: water reflections in Reimagined (branch next/water, from main 51d47d9)

**Status: in progress**

**Goal**: Look = Reimagined only - believable reflections on the game's water (SSR + fallback, fresnel, gentle
distortion, fade where SSR has no data), the game's own water look kept underneath; Faithful / Retro unchanged; env kill
switch; temporally stable; <= +0.4 ms GPU in a water scene on the owner's settings.

## Setup
- git / clang: dot-source C:\Users\tanih\Projects\sly2-decomp\scripts\env.ps1 (the worktree's tools\ is empty).
- build: `& <main>\.venv\Scripts\python.exe scripts\build_game.py --release --out <wt>\build\rel`.
- build\water\base\sly2.exe + gpu_shaders.h = main 51d47d9 (baseline, shader block compare).
- build\water\survey.exe = a debug build: PS2_R2_DBG=256 paints translucent pass-A vertices green, PS2_WATER_SCAN=1
  logs decoded blended / animated sub-batches and view-dependent-alpha decode failures, PS2_WATER_HIDE=1 (+ PS2_GPU_AB)
  drops view-dependent-alpha entries in A phases. Run it with M9_GAME_EXE=<path> (warp_run.ps1).
- Local helpers (not committed): build\water\tools\look.ps1 (pictures of a scene, Reimagined, owner's settings at
  1280x720, camera turning; -Scene, -Pad, -Extra, -NoX for direct jobs), shots.ps1 (light_shots copy that also reads
  tools\scenes.txt: m1_follow, m1_waterpump, m3_waterbug, m3_turret, m6_recon, m5_pickpocket), sheet.ps1 (contact sheet).

## Done
- Read the notes (reimagined*, modern-renderer*, r2.h, gpu_reim.h post pass, r2_render.c casters / game-lit mask).
- How the game draws water (m2_boardroom pool, survey runs): the pool SURFACE = R2-native prelit prop meshes (form 1),
  several stacked flat layers (00F1CE20 / D5F0 / DD30: z 8..9, vertex alpha 19..32; 00F1E960 a rippled rim, alpha 67),
  pass A blended (Cs-Cd)As+Cd with vertex alpha < AREF 126 (TEST 0x717EB: GEQUAL 126, AFAIL FB_ONLY) -> always fails the
  test: colour blended, NO Z written (the picture's depth there = the pool floor). The near part crossing the guard band
  is drawn by the VU clipper's fans (still the same R2 entry). WATERFALLS = lit-routine meshes with the view-dependent
  alpha routine 0x13F0 ([15].w): the R2 decoder leaves them exact (confirmed by hiding them: the falls vanish, the pool
  stays). No texture-animation (0x0D28 tanim) batches decoded in ep1 hub / m2. The game draws no reflection of its own
  on this water (no env map, no mirrored geometry seen).
- Code (first version, builds): r2.h R2_MF_WATER (pass A mflags bit 24) + r2_mesh.c classification + m->any_water;
  r2_render.c water_mask (shadow_sel 4, own pipeline vs/ps_r2m_wm); r2.hlsl R2_WATER r2_vs_water / r2_ps_water (flat faces
  only); shaders/water.hlsl (ps_reim_wssr half-res rays, ps_reim_wtaa filter + history, ps_reim_wcomp full-res blend);
  gpu_water.h (mask + passes, env, A/B bit 32768); gpu_reim.h hooks (include, mask after litmask, reflections before the
  bloom, release); gpu_exec.c PR_REIM_WA "reim-water".

## In progress
- First picture check of the reflections (m2_boardroom pool); surveys of ep1 hub / m1_follow / m7_boat_hack with the
  green debug (which water is a translucent R2 layer).

## Next
1. Look at the reflections (m2 pool, ep1 fountain), tune strength / F0 / ripple; DBG views.
2. Survey more levels with survey.exe (ep1 canal, ep3 waterbug / dam, ep4 / ep5 Prague, ep6 / ep7 Canada lakes).
3. Stability A/B (PS2_REIM_X=32768, PS2_GPU_AB_R8=4096) on a water path with stability_check; cost (GPU lock).
4. Faithful shader block compare vs build\water\base\gpu_shaders.h; gates; notes section in notes/reimagined.md.

## Findings / traps
- r2_mesh.c: texture animation 0x0D28 = a per-frame UV offset (B->tanim) in lit-routine meshes; a TEX0 swap stays exact;
  the view-dependent alpha routine (0x13F0, [15].w) stays exact (waterfalls).
- Every world mesh's pass A has ABE on with ALPHA 0x44 (blend class DUAL): "ABE" alone says nothing - translucency is
  the vertex alpha vs the alpha test's AREF.
- The machine is shared by ~5 jobs: game runs go at ~27 VBlanks/s; light_shots' default -Seconds is too short (use 420-600).
