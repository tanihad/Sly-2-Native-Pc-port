# WIP: characters in world shadows + static-world casting on by default (branch next/charshadow, from main 0a679ce)

**Status: complete** (2026-12-04). Results and design: notes/reimagined-lighting.md "Characters in world shadows".

**Goal**: Reimagined only - the static world (walls, roofs, trees) casts key-light shadows by default (env kill switch
PS2_REIM_SC_CAST=0); characters (the game-lit mask) darken mildly (~20-30 % max, soft) in world / non-character shadows,
no self-shadowing, no extra flicker. Faithful / Retro shaders byte-identical to main.

## Setup
- git / clang: dot-source C:\Users\tanih\Projects\sly2-decomp\scripts\env.ps1 (the worktree's tools\ is empty).
- build: `& <main>\.venv\Scripts\python.exe scripts\build_game.py --release --out <wt>\build\rel`.
- build\models\x4plus.bin copied from main; build\reimagine\texcache empty (main's is empty too).
- Local helpers (not committed): build\charshadow\tools\title.ps1 (intro runs), trees.ps1 (ep2 trees path),
  lum.ps1 (trees path DBG=11 + charlum, frames deleted), lumcmp.ps1 (two charlum outputs frame by frame).

## Done
- Baseline 0a679ce: build\charshadow\base\sly2.exe + gpu_shaders.h (shader block compare: build\charshadow\shcmp.py).
- 701d634: r2_render shadow_lit (1 unlit / 2 lit casters); gpu_reim.h sm_draw_frame (unlit -> copy RR.nc -> lit),
  RE.char_k (PS2_REIM_CHAR_SH, 0.25), RE.cur_char (PS2_REIM_X=16384 A/B), sc_cast default on, r_v3c (rc+152);
  light.hlsl: game-lit read the no-char map at t12 (r_smnc = r_praw) into x, static cache skipped on game-lit when
  char off, composite caps the characters' darkening at r_v3c.y, DBG=11 (picture on game-lit, magenta elsewhere).
  Shader compare: only the 9 REIM shaders differ.
- scripts/charlum.c (build\charlum.exe): mean luma of non-magenta pixels (DBG=11) or of a ref-dark silhouette.
- (paused by the owner 2026-12-03, resumed 2026-12-04; no leftover processes.)
- 70995c0: DBG=11 binds t29 in the composite (it was magenta everywhere).
- Shadow gate base (0a679ce), 3 runs: B world 0.048 / 0.056 / 0.042 per 1000 (0.462x median), stacked 0.34 %,
  char-light B 1.043 / 1.13 / 1.269 (median 1.13, 0.74x). PASS.
- v1 (k 0.25, gw mask weight), 3 runs: B world 0.037 / 0.054 / 0.092 (run 3 took another path: A stacked 3 %, motion
  0.787 - 4 games at once), char B 1.113 / 1.103 / 0.955 (0.66x). PASS. Rerun the final gate alone.
- Intro (Faithful dark mask, rect 800,250 700x800 @1440p): VBlank 3100 faith 8.9 / main 18.0 / v1 16.5; darkest
  (3150) 7.6 / 12.6 / 10.9 (static casting darkens the museum a little; Sly is not game-lit there).
- Trees lum v1 (off = CHAR_SH=0 SC_CAST=0 vs default): shadowed frames (517 of 811) 58.5 -> 46.7 (0.79), lowest 0.662,
  darkest 36.6 -> 28.3; unshadowed 59.6 -> 62.4 (exposure rises with static casting). Lowest too low: half-masked
  pixels (blurred sh.w) took the world's full shadow -> fce789b (v2): gc = saturate(2 gw).
- run_tests + 28 unit suites green on v1 (runtime code since: shader only).

- v2 lum (vs off): k 0.25 shadowed 55.4 -> 44.6 (0.80), lowest 0.669, darkest 36.6 -> 28.8; k 0.20 shadowed 55.1 ->
  45.5 (0.83), lowest 0.707, darkest 30.5; unshadowed 63.6 -> 64.4. The lowest stays ~0.1 below 1 - k (curve, clarity,
  bloom around him). Picked k = 0.20 (28ea037, v3): worst frame 29 % darker, typical 17 %.
- v3 gate alone, 3 runs: PASS - B world 0.042 / 0.037 / 0.037 (0.446x), stacked 0.32 %, char B 1.009 / 0.939 / 0.939
  (0.572x). Static casting's history / pop filter apply (x channel); no tent PCF needed for the cache.
- v3 cost (X=16512, ~21 800 frames a phase): 6.276 -> 6.428 ms (+0.152; reim-smap 0.054 -> 0.177, reim-shadow
  0.331 -> 0.350); per-frame mean 6.309 -> 6.428, p99 9.570 -> 9.727.

- cost X=16384 (characters only): 6.400 -> 6.451 (+0.051; reim-smap +0.061, reim-shadow +0.009).
- Gates on v3: gpu_diff_all 28/28; m9_exact S1+S3 -Game all identical (base = main's gpu_diff_mixed_s1 gs_replay copy);
  r2_sweep Faithful 9/9. Notes section "Characters in world shadows" written (gates line pending).

- r2_sweep Reimagined (PS2_REIMAGINE=1) 9/9. reim_stability_gate warm PASS (orbit 0.946x, trees 0.995x), -Cold PASS
  (0.978x, 1.079x). run_tests 20 PASS / 0 FAIL; shader compare on final: 9 REIM differ only.
- Unit suites on final: 27/28; `shot` fails for main's base exe too (black picture at pad frame 300 with ~8 other
  games on the GPU) - environmental; it passed on v1 when the PC was quieter.
- gfx_stress -Cold: the PC is shared by 5 other jobs (up to 8 games at once, GPU 100 %, VRAM full); runs starved (0 /
  11 changes, logs freezing for minutes). Base exe alone 1 x 600 s: PASS 2045 changes; v3 1 x 600 s: 262 changes, 0
  crashes, ran to the end (slow, not hung). GPU lock helper: build\charshadow\tools\locked.ps1.

- gfx_stress -Cold -Seconds 900, 2 runs, under the lock: PASS (6330 changes, 0 crashes). `shot` retried: fails, as
  main's exe does on this PC now.

## Next
- none (owner: look check in motion; the cap 0.20 vs 0.25).

## Findings / traps
- `rd` is a PowerShell alias of Remove-Item: a helper function named rd deleted its input files.
- The 4 game runs at once let one gate run take another path (A numbers differ too): judge gates run alone.
