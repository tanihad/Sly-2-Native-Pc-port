# WIP: sharp HUD and menus (branch next/hudhd, worktree sly2-worktrees\hudhd, from main 51d47d9)

**Status: complete** (2026-12-04). Write-up: notes/d3d11-renderer.md "Sharp HUD and menus"; switches notes/settings.md.

**Goal**: the 2D layer (HUD, menus, fonts, title text) crisp at the output resolution (2560x1440) instead of
low-res native pixels stretched; every look (Retro keeps the original), env kill switch, <= +0.3 ms GPU.

## Done
- Census (PS2_HUDHD_LOG): the gameplay HUD and pause menu are vector art (untextured triangles, line pixels, the vector
  font); textured 2D is rare (title logo).
- Main cause found: every modern frame was shown from the integer grid (mft_present's fallback materialized every twin,
  incl. the back buffer just drawn -> the next PRESENT fell back too, forever). Fix: only the displayed targets
  (PS2_HUDHD_PRESENT=0: old).
- 2D edge anti-aliasing in modern frames (ps_mft_hudaa: FXAA where the 2D added an edge; per display target slots;
  PS2_HUDHD_AA=0).
- HUD-hinted sprites per sample, bilinear HUD textures through tex_hd (Catmull-Rom clamped); grid sample 0 exact.
- Everything off in Retro (gfx.c) and with PS2_HUDHD=0; in-run A/B bit PS2_GPU_AB_R8=16384.
- Tools: scripts\hud_shots.ps1, PS2_HUDHD_SHOT / _LOG / _DBG, r2_sweep / mft_pops -Look, dump slots hold 4K pictures.
- Gates all pass (numbers in the notes section); cost: in-run A/B -1.21 ms GPU (cheaper).

## Next
- (owner) judge the modern frames now shown as drawn (MSAA 2x at the output resolution instead of the grid's
  supersampled picture): PS2_HUDHD_PRESENT=0 shows the old way for a side-by-side in his own game.
- Possible follow-up: 2D anti-aliasing for grid frames (menus without 3D, loading, Binocucom) - they stay on the 4x grid.

## Findings / traps
- PS2_DUMP_FRAMES read-back slots held 1024*1024*s*kx pixels: with the governor at 1x a 2560x1440 modern picture did not
  fit (fixed: >= 4096x2304). Use PS2_HUDHD_SHOT for modern pictures (no dump read-back involved).
- A weak `debug_write_png` declaration resolved to NULL in the game's link (PS2_PRESENT_DUMP writes nothing, not fixed).
- The GPU is shared (90-100 % busy): runs go at ~half speed; the title appears between VBlank ~2300 and ~3800.
- Pad script "+N" is relative to the previous token. An empty -Env '' through powershell -File breaks the call.
- `(int compare) << 49` is UB (clang dropped the code): cast to uint64_t first.
- PS2 double buffering: the PRESENT shows the buffer drawn in the previous frame - per-frame state for "the picture
  being shown" must be kept per target.
