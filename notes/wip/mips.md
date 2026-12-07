# wip: mips (sharper, non-shimmering distant surfaces)

Status: complete. Branch next/mips (worktree C:\Users\tanih\Projects\sly2-worktrees\mips, from main 8cd7f3b).

**Goal**: distant ground / roofs / walls stop shimmering in motion (mips + anisotropic), no blur up close, <= +0.3 ms;
Reimagined surely, Faithful only a pure sampling-quality change, Retro off.

## Findings (start)

- Mips + 16x anisotropic ALREADY exist for every enhanced image (next/tex, 1369b4d): cs_et_mip (Catmull-Rom halfway,
  clamped), coverage-preserving alpha (cs_et_cov / cs_et_store), SampleGrad with S/Q T/Q derivatives (etex.hlsli,
  etn.hlsli), trilinear + PS2_TEX_ANISO (16) in gpu_tex.h et_init; AI images built over the Enhanced slot get the same
  mips; BC7 copies encode every level (bc7.hlsl). Cache x4plus-v3 stores level 0 only: mips are built at load already.
- The exact path (gs.hlsl tex_sample, SPEC_NOLOD) is untouched; the HUD (phase B sprites, DF_HUDHD) never reaches et_sample.
- Suspect for the remaining shimmer: the LOD bias **-0.75** (e_ps.x = 2^-0.75: gradients x0.59 -> ~1.7 texels per pixel
  at the chosen level) on 4x AI images with clarity boost, and the same bias on the surface maps (normal maps: lighting
  shimmer). To measure: in-run A/B of the sampling (new R8P bit), stability_check at small blocks.
- No anisotropic setting exists (notes/settings.md). Plan: by the Quality like the local lights (gfx.c).

## Done

- Baseline exe build\mips\base\sly2.exe + gpu_shaders.h (main 8cd7f3b), gs_replay copy build\mips\base\gs_replay.exe;
  owner's AI cache copied to build\reimagine\texcache\reimagined, model build\models\x4plus.bin. Build:
  `python scripts\build_game.py --release --out build\rel` (env from the main checkout's scripts\env.ps1).
- d5db898: gpu_tex.h (et_mips_look, et_aniso_want, et_samplers - live re-creation, bias in et_bind_ps: e_ps.x colour,
  new e_ps2.x maps; job flag 8 = windowed-sinc mips), tex.hlsl cs_et_mip 6-tap branch, etex.hlsli e_ps2, etn.hlsli,
  gpu_exec.c R8P_MIPS = 0x100000, gfx.c gpu_tex_aniso_config (Low 1, Medium 8, else 16), stability_check.c "detail"
  (argv[10]), scripts\mips_ab.ps1 (in-run A/B, owner's settings, 2x2 blocks, far / near / all + detail).
- run_tests 16/16 on d5db898. Coverage (PS2_TEX_DBG=1, ep1 hub Reimagined): every world surface enhanced; not: sky +
  horizon silhouettes, the fountain's water, a cloth awning.
- Local helper build\mips\locked.ps1 -Cmd "..." -Log file: runs under the GPU lock.

- Game A/B o1 (orbit, 300 pictures, bias 0 + sinc; under the lock): far flicker 0.946x, detail 0.865x at 2x2 blocks -
  the orbit is too fast (legit pixel-scale change everywhere) and passes close walls; not a shimmer measure. The other
  four runs of that batch produced no pictures: the PC is overloaded (6 jobs, our process's VRAM budget ~1.4 GB, "no
  room for the net", tex-build 100+ ms, ~6-18 VBlanks/s): runs need -Seconds 600-900.
- scripts/mip_sim.c (abb3378): offline simulator - ground plane, slow camera, 16 most detailed AI cache images
  (build\mips\simtex), D3D11-like trilinear + aniso vs a 16x16 supersampled reference. Averages (build\mips\sim_all_keep.txt):
  old (cubic, -0.75, 16x) far flicker 1.339 / error 4.31 / detail 1.26, near 1.736 / 2.55 / 1.26; sinc -0.25: far
  0.819 / 2.06 / 1.02, near 0.578 / 0.89 / 1.04; sinc 0: 0.750 / 1.54 / 0.91, near 0.660 / 1.04 / 0.92; cubic -0.25
  0.873 / 2.22 / 1.06. Chosen: colour -0.25 from the sinc chain (detail = the ideal's, flicker 0.61x far, 0.33x near),
  maps 0. 8x vs 16x: same flicker, error 2.10 vs 2.06.
- Decision: Faithful gets it too (pure sampling change: level 0 / close-ups identical, only LOD choice + mip filter);
  PS2_TEX_MIPS_F=0 keeps Faithful at 0.1.1359. Env renamed: PS2_TEX_LOD (-0.25), PS2_TEX_LOD_N (0).

- Pan shot: rxA0 = no camera motion (dead zone), rxC0 ~8 px per picture, **rxB0 ~2.5 px** (default). View: the ep1
  hub square (theatre, fountain, houses) past Sly on the balcony.
- Gates (correctness, final code abb3378 + docs): run_tests 16/16; units 27/28 (`shot` fails: the known flake, also on
  main's exe per notes/wip/charshadow.md); gpu_diff_all 28/28; m9_exact S1+S3 -Game all identical (base
  build\mips\base\gs_replay.exe).

- Locked batch done before the merge (build\mips\batch.log): pan A/B (in the notes), cost -0.03 ms, stability warm PASS
  (orbit 0.948x, trees 1.04x), -Cold PASS (0.934x, 1.064x), tex_pop PASS (0 visible swaps), shadow -Runs 3 PASS,
  gfx_stress -Cold PASS (1922 changes, 0 crashes). Notes section filled (9aef682).
- Merged main 0003e21 (prepall) -> 48e48b1; rebuilt; run_tests 16/16, units 27/28 (shot: "picture content" flake),
  gpu_diff_all 28/28, m9_exact all identical.

- Final (merged tree 48e48b1 + 3e27c08 r2_sweep -TfSeconds): r2_sweep Faithful 9/9 and Reimagined 9/9 (tf with
  -TfSeconds 600), reim_stability_gate -Cold PASS, warm PASS on rerun (0.939x / 1.013x; the first merged warm run
  failed trees 1.59x with 245 pictures while a sweep shared the GPU), tex_pop PASS, shadow -Runs 3 PASS, gfx_stress
  -Cold PASS. Notes: notes/enhanced-textures.md "Distant surfaces", notes/settings.md (aniso by Quality).

## Owner decisions

- Faithful gets the new sampling too (pure sampling change); PS2_TEX_MIPS_F=0 would keep Faithful at 0.1.1359.
- Quality -> anisotropic: Low off, Medium 8x, High / Ultra / Custom 16x.
