# WIP: HDR output (branch next/hdr, worktree sly2-worktrees\hdr, from main 51d47d9)

**Goal**: HDR display mode (HDR10 / scRGB flip-model swap chain), detection via IDXGIOutput6, Options entries
(HDR On/Off, brightness, peak), inverse tone mapping that keeps the look (HUD/menus/movies at paper white, highlights
extended), SDR byte-identical when off, settings persisted, graceful monitor / Windows-HDR changes.

**Status**: in progress (code complete; verification + gates)

## Done
- Design + code: runtime/gpu/gpu_hdr.h, gpu_hdr_mft.h, shaders (present.hlsl HDR=1..3, hdr.hlsl), settings keys
  ([display] hdr / hdr_paper_white / hdr_peak), gfx.c apply, menu rows (Display page), menu_overlay (active query, FP16
  screenshots), window.c stress action h, gpu_exec.c R8P_HDR. notes/hdr.md written (results pending).
- Shader DXBC: all 344 existing identical (scripts/shader_blobs_cmp.py build\base_gpu_shaders.h build\gen\gpu_shaders.h).
- Detection on this PC: DISPLAY1 HDR capable (advanced colour supported), Windows HDR off -> SDR (unchanged).
- Windowed stress: PS2_HDR_FORCE=1 PS2_HDR_FORMAT=scrgb PS2_HDR_TOGGLE=45: 72 switches, 0 failures, no crash.
- Numeric dump check (build\hdr\dump2, HDR10 200/1000, ep1 hub, blur on): PASS (black 0, HUD <= paper, model <= 2.1%).
- run_tests 16/16; menu unit 463/463.

## In progress
- V1 verification run (build\hdr\v1: title + hub, show_fps on -> composite path) ; all unit suites (scratchpad units.ps1)

## Next
1. hdr_check on V1; V2: Faithful scRGB 250/600 (blur off); forced HDR10 window run (graceful refusal).
2. Perf: lock C:\Users\tanih\Projects\sly2-worktrees\gpu-measure.lock, headless A/B PS2_GPU_AB=600 PS2_GPU_AB_R8=16384
   + PS2_GPU_FT; owner settings 165 fps.
3. Gates: gpu_diff_all (-CorpusRoot C:\Users\tanih\Projects\sly2-corpus), m9_exact S1+S3 -Game (base: copy of
   sly2-decomp\build\gpu_diff_mixed_s1\gs_replay.exe into build\base_m9\), r2_sweep Faithful+Reimagined,
   reim_stability_gate warm + -Cold, gfx_stress_gate -Cold (+ an extra run with actions incl. h + PS2_HDR_HEADLESS).
4. notes/hdr.md results, notes/settings.md rows, pc-menu.md mention; cleanup build dir; mark complete.

## Findings / traps
- worktree has no tools\: use C:\Users\tanih\Projects\sly2-decomp\tools (git, llvm-mingw).
- PC heavily loaded by other jobs' game runs: headless runs need long -Seconds; dump by VBlank (PS2_HDR_DUMP_AT).
- warp_run's START anchor needs the release build (build\rel).
- an ini without [settings] version = 2 is migrated to borderless (a "windowed" test run covered the screen once).
- gpu_present_compose has a local `H` (int): use hdr_on() there, not H.active.
- HDR10 10-bit PQ + BT.2020 round trip: up to ~2.1 % channel error on dark / saturated pixels (checker tolerance 2.5 %).
