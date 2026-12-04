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
- (nothing yet)

## In progress
- baseline build of 0a679ce -> build\charshadow\base\sly2.exe

## Next
1. r2_render.c: shadow_lit filter (unlit only / lit only) for the per-frame casters.
2. reim_smap: per-frame map drawn unlit first, copied to a no-character map, then the lit casters.
3. light.hlsl ps_reim_shadow: game-lit pixels sample the no-character map; x channel = min(static, that) on game-lit.
4. composite: game-lit darkening capped at PS2_REIM_CHAR_SH (default ~0.25); r_v3c cb.
5. PS2_REIM_SC_CAST default on; consider the tent PCF for the cache.
6. Measure: shadow gate (base vs new), Sly luminance (trees path, museum intro), prof cost.
7. Full gates, notes, complete.

## Findings / traps
