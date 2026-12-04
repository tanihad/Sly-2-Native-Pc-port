# WIP: sharp HUD and menus (branch next/hudhd, worktree sly2-worktrees\hudhd, from main 51d47d9)

**Status: in progress**

**Goal**: the 2D layer (HUD, menus, fonts, title text) crisp at the output resolution (2560x1440) instead of
low-res native pixels stretched; every look (Retro: see notes/settings.md), env kill switch, <= +0.3 ms GPU.

## Done
- (start) git/clang from main's tools (main's scripts\env.ps1, then cd worktree); worktree tools\ is empty.
- Baseline exe build\base\sly2.exe (+ gpu_shaders.h) = 51d47d9.
- scripts\hud_shots.ps1: owner's settings, warp scenario; mft_<vb>.png (PS2_HUDHD_SHOT, modern frames as presented) or
  -Grid (frame dumps) into build\hudshots\<Name>.
- Diagnostics: PS2_HUDHD_LOG=1 (gpu_front.c hudhd_log: one line per new kind of HUD-hinted primitive; MFT present /
  grid-frame lines), PS2_HUDHD_DBG=1 (what the HD rules read is magenta), PS2_HUDHD_SHOT=<dir>:<from>:<n>:<every>.
- Implementation v1 (345bfa2+): DF_HUDHD draw flag (gpu_exec.c hudhd_on: gfx.c look != retro, PS2_HUDHD=0|1 wins);
  gs.hlsl: HUD-hinted sprites take U/V per sample (grid samples != 0, MFT phase B via g_hsub), bilinear vram textures
  through tex_hd (Catmull-Rom 4x4 clamped to the 2x2 range); mft.hlsl mft_tri_frag + ps_mft_q the same.

## In progress
- v2 done (present fallback fix 145df2b, 2D AA slots 926777c). Gates so far: run_tests 16/16, unit suites all exit 0 but shot (re-run), gpu_diff_all 28/28, m9_exact S1+S3 -Game identical. Waiting for the GPU lock: cost A/B, r2_sweep F+R, reim_stability warm+cold, gfx_stress -Cold.

## Next
1. Judge v1; the gameplay HUD is vector - its look at 1440p is about edges (aliasing), see Findings.
2. Gates, notes (d3d11-renderer.md section), report.

## Findings / traps
- PS2_DUMP_FRAMES read-back slots hold 1024*1024*s*kx pixels (s = run scale): with the governor at 1x (GPU shared by
  other jobs) a 2560x1440 MFT picture does not fit -> the dump is the native picture (796x448). Use PS2_GS_GOVERNOR=0.
  Even then dumped VBlanks of modern frames came out as grid pictures ("MFT frame shows the grid (truth 0)"): use
  PS2_HUDHD_SHOT for modern frames.
- The GPU is shared (91-100 % busy from other jobs): the game runs at ~half speed; the title appears between VBlank
  ~2300 and ~3800 - shot windows must be wide (hud_shots -At 4600 -Count 14 -Every 160).
- Pad script "+N" is relative to the previous token. An empty -Env '' through powershell -File breaks the call.
- `(int compare) << 49` is UB (clang dropped the code): cast to uint64_t first.
- The 2D layer's primitives (PS2_HUDHD_LOG census): gameplay HUD (ep3 hub, health, L3 counters, Binocucom) = only
  UNTEXTURED triangles + line pixels (vector art; ws_ep3_hud corpus replay: no textured or sprite 2D at all). Pause
  and title: + the title logo (256x128 PSMT8, bilinear, STQ triangles: soft at 2.7x) + flat sprites. Text is the
  game's vector font (stencil triangles + cover). So most of the 2D is already resolution-independent; at 1440p its
  edges are aliased (MFT phase B: 1 sample per output pixel; grid 4x: 5 x 8 samples, downsampled 1792 -> 1440 rows).
- gs_replay --game with HD on/off/DBG: game-pic-hash identical on ws_ep3_hud, ws_museum169, pause_save, thiefnet,
  fix-perf title (no textured/sprite HUD-hinted primitives there; gpu-C recordings predate the hints).
