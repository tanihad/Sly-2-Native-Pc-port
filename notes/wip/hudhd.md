# WIP: sharp HUD and menus (branch next/hudhd, worktree sly2-worktrees\hudhd, from main 51d47d9)

**Status: in progress**

**Goal**: the 2D layer (HUD, menus, fonts, title text) crisp at the output resolution (2560x1440) instead of
low-res native pixels stretched; every look (Retro: see notes/settings.md), env kill switch, <= +0.3 ms GPU.

## Done
- (start) git/clang from main's tools (main's scripts\env.ps1, then cd worktree); worktree tools\ is empty.
- Baseline exe build\base\sly2.exe (+ gpu_shaders.h) = 51d47d9.
- scripts\hud_shots.ps1: owner's settings, warp scenario, dumps VBlanks At + k*Every into build\hudshots\<Name>.
- Diagnostic PS2_HUDHD_LOG=1 (gpu_front.c hudhd_log): one line per new kind of HUD-hinted primitive.

## In progress
- Captures: HUD counters (L3), pause, title at 1440p; why the dumped frames are grid frames.

## Next
1. Decide the fix from the captures (sprites single-rate / grid frames / textures).
2. Implement with a kill switch; gates; notes; report.

## Findings / traps
- PS2_DUMP_FRAMES read-back slots hold 1024*1024*s*kx pixels (s = run scale): with the governor at 1x (GPU shared by
  other jobs) a 2560x1440 MFT picture does not fit -> the dump is the native picture (796x448). Use PS2_GS_GOVERNOR=0.
- The GPU is shared (91 % busy from other jobs): the game runs below real time; hud_shots' watchdog = 2x + 30 s.
- Pad script "+N" is relative to the previous token (after -Play's cross: "+1100:l3:10" ~ VBlank 5440 in ep3).
- `(int compare) << 49` is UB (clang dropped the code): cast to uint64_t first.
- The gameplay HUD (health blob, Sly head, meters) is mostly UNTEXTURED triangles (vector art, cls 0 tme 0): already
  resolution-independent on the grid and in MFT phase B.
