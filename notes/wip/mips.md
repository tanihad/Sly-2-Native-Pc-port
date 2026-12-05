# wip: mips (sharper, non-shimmering distant surfaces)

Status: in progress. Branch next/mips (worktree C:\Users\tanih\Projects\sly2-worktrees\mips, from main 8cd7f3b).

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

## In progress

- A/B runs under the lock (orbit -Keep tag o1, trees t1): log build\mips\ab1.log.

## Next

1. Read A/B; try PS2_TEX_BIAS_R -0.25 / -0.5, PS2_TEX_MIPF=0 (cubic) to separate bias vs mip filter; check pictures
   (blur up close).
2. Faithful A/B with PS2_TEX_MIPS_F=1 for the report (default: Faithful unchanged).
3. Cost (lock): light_shots -Phase 24 -Fps unlimited PS2_GPU_AB_R8=1048576 -> ab-gpu / ab-worst.
4. Gates, notes section in notes/enhanced-textures.md + settings.md (aniso by Quality).
