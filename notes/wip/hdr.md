# WIP: HDR output (branch next/hdr, worktree sly2-worktrees\hdr, from main 51d47d9)

**Goal**: HDR display mode (HDR10 / scRGB flip-model swap chain), detection via IDXGIOutput6, Options entries
(HDR On/Off, brightness, peak), inverse tone mapping that keeps the look (HUD/menus/movies at paper white, highlights
extended), SDR byte-identical when off, settings persisted, graceful monitor / Windows-HDR changes.

**Status**: in progress (gates)

## Done
- Code: runtime/gpu/gpu_hdr.h, gpu_hdr_mft.h, shaders (present.hlsl HDR=1..3, hdr.hlsl), settings keys, gfx.c, menu rows,
  menu_overlay (active query, FP16 screenshots), window.c stress action h, gpu_exec.c R8P_HDR + PR_HDR profile.
- notes/hdr.md (design, verification, cost), settings.md, pc-menu.md.
- Gates: run_tests 16/16; unit suites all pass except `shot` (fails the same with main's exe under load: flake);
  gpu_diff_all 28/28; m9_exact S1+S3 -Game 56/56 identical; shaders 344/344 identical; reim_stability_gate warm PASS
  (orbit 1.055x, trees 1.046x).
- Numeric: hdr_check PASS on dump2, v1, v2. Perf: HDR on ~+0.1 ms (present), mask 0.005 ms; off 0.

## In progress
- reim_stability_gate -Cold (lock held by hdr)

## Next
1. gfx_stress_gate -Cold (lock); optionally a stress run with actions incl. h + PS2_HDR_HEADLESS.
2. r2_sweep Faithful (ep1,ep3,m2_boardroom tfo,tfb,mf) + Reimagined (PS2_TEX_AI=1 PS2_REIMAGINE=1: ep1,m2_boardroom
   tfo,mf) - first try failed with NO DATA from load (tf runs time out); rerun when quieter.
3. Rerun shot unit when quiet. Cleanup build (keep build\rel\sly2.exe), release lock, mark complete, report.

## Findings / traps
- worktree has no tools\: use C:\Users\tanih\Projects\sly2-decomp\tools (git, llvm-mingw).
- PC heavily loaded by other jobs' game runs: headless runs need long -Seconds; dump by VBlank (PS2_HDR_DUMP_AT).
- warp_run's START anchor needs the release build (build\rel).
- an ini without [settings] version = 2 is migrated to borderless (a "windowed" test run covered the screen once).
- gpu_present_compose has a local `H` (int): use hdr_on() there, not H.active.
- PS t0 holds the frame's vram view for the executor's draws: passes inside a frame must use t14+ (as light.hlsl).
- HDR10 10-bit PQ + BT.2020 round trip: up to ~2 % channel error on dark / saturated pixels (checker tolerances).
- whole-frame A/B times under shared load are noise (B-A +2..5 ms both ways); use PS2_GPU_PROF categories.
