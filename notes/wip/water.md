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

- Pictures: m2 pool (DBG=1 mask covers the whole pool incl. the near part, not Sly / falls; DBG=2 shows the mirrored pool
  edge, Sly, the falls with a gentle ripple), ep1 hub fountain basin (mask magenta). m7 boat hack harbour and m3 waterbug
  fountain: NO mask on the water (m7: green debug shows no translucent R2 layer on the sea; ~380 R2M_VERTEX re-decode
  failures per run of lit-routine meshes whose DMA changes per frame = animated water on the exact path, not covered).
- Stability A/B (build\water\tools\wstab.ps1, m2 pool, 120 fps, PS2_REIM_WATER_AB=1, 1280x720): whole picture flicker per
  motion B/A 1.07x (thr 3), dark 1.006x, thr 12 0.93x; lower half (the water) thr 3 1.14x, thr 6 0.95x, thr 12 0.81x;
  pops 4.14 -> 4.01. (60 fps runs repeat pictures under load: phases mislabelled - use 120.)
- Gates so far (code fc4aff5 + sky 0.4): run_tests 21 PASS 0 FAIL; units 27/28 exit 0 (shot: "picture content" = the
  known loaded-PC flake, rerun quiet); gpu_diff_all 28/28; Faithful shaders byte-identical (344, 6 new).

- m9_exact S1+S3 -Game all identical; r2_sweep Faithful 9/9 (code 71b5498; later commits only touch water.hlsl).
- m2 tfo (Reimagined) found the water's own splash particles blinking twice as bright in their reflection (blobs 20 > 16;
  Reimagined without water 13): fixes 3285e4a (no hits within 80 units of the surface) + fb6d015 (history clamp widened by
  25 % of the range, reflected highlights above 0.6 compressed) -> blobs 10 / 6 / 0 in three runs.
- r2_sweep Reimagined 9/9 on fb6d015 (ep1 / ep3 / m2 x tfo, tfb, mf).

- reim_stability_gate warm PASS (orbit 1.014x, trees 1.001x). Cost runs under heavy GPU sharing (other jobs' games):
  ep2 hub (no visible water; hidden shared water props still drawn) B reim-water 0.063 ms; m2 cost run never reached the
  pool (165 fps + slow machine: START at VBlank 5787, +9000 not reached) - redo with +4000 / FROM 0.

- reim_stability_gate -Cold PASS (orbit 0.984x, trees 1.043x). gfx_stress_gate -Cold FAIL on time only: 167 changes in 2
  runs, 0 crashes, run 2 stopped early (slow shared machine, 300 s): queued again with -Seconds 900 (timed2.ps1, log
  build\water\timed2.log) together with the m2 cost run.

- reim_shadow_gate -Runs 3 PASS (stacked 2.31% -> 0.3%, world 0.546x, character light 0.838x).

## In progress
- Waiting for the GPU lock: cost (build\water\tools\wcost.ps1, m2 pool + ep2 hub), reim_stability_gate warm + -Cold,
  gfx_stress_gate -Cold, reim_shadow_gate -Runs 3. Running unattended: build\water\tools\timed.ps1 (waits for the lock, runs all six, frees it; log build\water\timed.log).
  Unit suite "shot" passed on a quieter PC (units 28/28). Then: notes numbers, final.

## Next
1. Look at the reflections (m2 pool, ep1 fountain), tune strength / F0 / ripple; DBG views.
2. Survey more levels with survey.exe (ep1 canal, ep3 waterbug / dam, ep4 / ep5 Prague, ep6 / ep7 Canada lakes).
3. Stability A/B (PS2_REIM_X=32768, PS2_GPU_AB_R8=4096) on a water path with stability_check; cost (GPU lock).
4. Faithful shader block compare vs build\water\base\gpu_shaders.h; gates; notes section in notes/reimagined.md.

## Findings / traps
- .NET file calls ([IO.File]) resolve relative paths against the process directory (the main checkout!): absolute paths
  only (an empty notes\wip\water.md was created there once by mistake and removed at once).
- r2_mesh.c: texture animation 0x0D28 = a per-frame UV offset (B->tanim) in lit-routine meshes; a TEX0 swap stays exact;
  the view-dependent alpha routine (0x13F0, [15].w) stays exact (waterfalls).
- Every world mesh's pass A has ABE on with ALPHA 0x44 (blend class DUAL): "ABE" alone says nothing - translucency is
  the vertex alpha vs the alpha test's AREF.
- The machine is shared by ~5 jobs: game runs go at ~27 VBlanks/s; light_shots' default -Seconds is too short (use 420-600).
