# WIP: characters in world shadows + static-world casting on by default (branch next/charshadow, from main 0a679ce)

**Status: in progress**

**Goal**: Reimagined only - the static world (walls, roofs, trees) casts key-light shadows by default (env kill switch
PS2_REIM_SC_CAST=0); characters (the game-lit mask) darken mildly (~20-30 % max, soft) in world / non-character shadows,
no self-shadowing, no extra flicker. Faithful / Retro shaders byte-identical to main.

## Setup
- git / clang: dot-source C:\Users\tanih\Projects\sly2-decomp\scripts\env.ps1 (the worktree's tools\ is empty).
- build: `& <main>\.venv\Scripts\python.exe scripts\build_game.py --release --out <wt>\build\rel`.
- build\models\x4plus.bin copied from main; build\reimagine\texcache empty (main's is empty too).

## Done
- Baseline 0a679ce: build\charshadow\base\sly2.exe + gpu_shaders.h (shader block compare: build\charshadow\shcmp.py).
- 701d634: r2_render shadow_lit (1 unlit / 2 lit casters); gpu_reim.h sm_draw_frame (unlit -> copy RR.nc -> lit),
  RE.char_k (PS2_REIM_CHAR_SH, 0.25), RE.cur_char (PS2_REIM_X=16384 A/B), sc_cast default on, r_v3c (rc+152);
  light.hlsl: game-lit read the no-char map at t12 (r_smnc = r_praw) into x, static cache skipped on game-lit when
  char off, composite caps the characters' darkening at r_v3c.y, DBG=11 (picture on game-lit, magenta elsewhere).
  Shader compare: only the 9 REIM shaders differ.
- scripts/charlum.c (build\charlum.exe): mean luma of non-magenta pixels (DBG=11) or of a ref-dark silhouette.
- build\charshadow\tools\title.ps1: intro runs (copy of shadows' helper).

## In progress
- shadow gate -Runs 3 on base (Tag base); intro runs (faith/base/new, VBlank 2750..3250 every 50).

## Next
1. Shadow gate on new; Sly luminance trees path (DBG=11, main-equivalent = CHAR_SH=0 SC_CAST=0 vs default).
2. Tune CHAR_SH; consider the tent PCF for the static cache.
3. Cost: in-run A/B PS2_REIM_X=16512 (128 static casting + 16384 chars), PS2_GPU_PROF=1.
4. Full gates, notes, complete.

## Findings / traps
