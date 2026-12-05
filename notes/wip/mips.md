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

## In progress

- Baseline release build build\rel (main 8cd7f3b), owner's AI cache copied to build\reimagine\texcache\reimagined,
  model build\models\x4plus.bin.

## Next

1. A/B bit for the sampling (bias etc.), measurement script (orbit / trees, owner's settings, small blocks, region split
   far/near, sharpness).
2. Measure baseline; choose bias / mip filter for Reimagined; Faithful decision.
3. Aniso by Quality (gfx.c -> gpu_tex), env kill switch.
4. VRAM before/after, cost (lock), gates, notes section in notes/enhanced-textures.md.
