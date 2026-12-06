# fastload: skip intro logos, faster loading

**Goal**: Options entry to skip the boot's logo/legal movie (+ the opening intro) straight to the title; measure every load
type on the owner's settings and cut what is artificial. Worktree sly2-worktrees\fastload, branch next/fastload (from
main 8cd7f3b).

## Done
- runtime/load_log.c + patches load_log_* (recomp/patches.py) + hook in ps2_runtime.c + disc read timing in cdvd.c:
  `PS2_LOAD_LOG=1` prints a timeline ("[load] t <s> v<vblank> ...": transition queued, load begin/end with EE CPU and
  disc reads, movie begin/end, widCurrent / wipe / pending changes).

- [game] intro option (settings.c/h, menu.c/h Display > Start-up intro), runtime/intro.c + patches intro_*: legal screen
  dropped from the playlist, opening skipped through its own START condition (waits for card worker + Reimagined title list).
- gpu_tex_ai.h: gpu_ai_level_ready (the level's own AI list built), gpu_art_uses (3D on/off for the load log).
- runtime/fastload.c + gs_thread.c: VBlank pictures not queued while the previous is in flight during start-up / loads
  (Reimagined: only once the level's list is ready). PS2_FASTLOAD=0 off. GS wait reasons in the load log.
- scripts/load_times.ps1 (+ -Retry: m1_neela Job Failed -> X). notes/loading.md draft. run_tests 16/16, 28 unit suites pass.

- Locked sessions 1+2 (build\loadtimes\session1.txt / session2.txt): table in notes/loading.md. Session 2 on final code:
  tex_pop_gate PASS (0 visible), gfx_stress_gate -Cold PASS (1995 changes). Main 0003e21 merged (61c0292, menu.h conflict:
  both rows kept).

## In progress
- Final gates on the merged tree: run_tests 16/16; unit suites, gpu_diff_all, m9_exact running; then a locked session
  (tex_pop, gfx_stress -Cold, a5 + apl2 playthrough) on the merged exe.

## Next
1. progress.md entry, cleanup (build dir: keep build\rel\sly2.exe), Status: complete, final commit, report.

## Findings / traps
- Movie skip exists in the game (0x1B3DB4 mask 0x91F) except movie 0x2A39A8 on first view per session (flag 0x2F68F8).
- Death by poking sly.hpCur (0x3D4AB0) = 0 does nothing; the retry scenario (Neyla bored -> Job Failed -> X) stands in.
- Unlocked runs are meaningless for timing (other jobs: 15-40 VBlanks/s, wipes 20 s).
- One unlocked skip run (rt1) lost the title START (no transition); not reproduced (rt3 OK) - recheck in playthrough.
- **[IO.File] paths are relative to the .NET current directory = the MAIN checkout**, not PowerShell's location: always
  pass absolute paths ("$PWD\..."). (Once wrote to main by accident; reverted with git checkout, nothing else touched.)
- git is not on PATH: use C:\Users\tanih\Projects\sly2-decomp\tools\git\cmd.
- Boot sequence object 0x2E1E88 (built by 0x1A4E08, ops of 0x1C bytes from +4, run by 0x1A4E80; op table 0x2A6A20):
  op0 movie (descriptor 0x2A3868 = the legal card "Sly 2 ... trademark of SCEA / developed by Sucker Punch") queued into
  the playlist 0x2F66B0 (0x1B3A48) + a no-wipe transition to desc 0x2BFCA0; the playlist plays inside the main loop's
  load (0x20EB2C -> 0x1B3B08); op5 memory card check; op2 transition to the title world (desc 0x2A38A8, flags 1, wipe 0x30A).
- The title world (wid 0) plays the opening (~28 s: narrated intro + "Sly Cooper the thief" card) then the title screen;
  START skips it through a level-script button condition (0x1E4048 jal 0x187D80, mask at cond +0x10).
- Measured (release, headless, default settings): process start -> movie 1.1-1.6 s, legal movie 4.5 s, title world load
  0.26 s (10.7 MB), title screen ~35 s after start without a press. Title -> ep2 hub (Resume): 0.35 s load (12.5 MB,
  EE CPU 0.27 s, disc 0.007 s), one black frame. Disc reads are host reads (no emulated seek); IOP sceCdRead completes at
  the next IOP pass (~1 ms).
- Level load = main loop 0x20E890 when game 0x3DD490 +0x3BF0 is set (transition 0x22B490 -> 0x20DF80, or through the
  wipe 0x443740: state 0 idle, 1 out (label 0x311), 3 -> pending, 2 in (0x30F), label 0x314 = done).
