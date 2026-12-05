# fastload: skip intro logos, faster loading

**Goal**: Options entry to skip the boot's logo/legal movie (+ the opening intro) straight to the title; measure every load
type on the owner's settings and cut what is artificial. Worktree sly2-worktrees\fastload, branch next/fastload (from
main 8cd7f3b).

## Done
- runtime/load_log.c + patches load_log_* (recomp/patches.py) + hook in ps2_runtime.c + disc read timing in cdvd.c:
  `PS2_LOAD_LOG=1` prints a timeline ("[load] t <s> v<vblank> ...": transition queued, load begin/end with EE CPU and
  disc reads, movie begin/end, widCurrent / wipe / pending changes).

## In progress
- intro skip design (below), then the load-type measurements.

## Next
1. Option [game] intro (skip | show), Options menu row, patches: drop the legal movie from the boot playlist; answer the
   opening's scripted START check (0x1E4050 site) once the title's AI preload is done (Reimagined) or at once.
2. Measurement script (scripts/load_times.ps1): boot->title, title->hub, hub->job (PS2_TASK_SET j<oid>:<world>),
   job->hub (w<world>), death/retry, warps; owner's settings, warm cache seed build\prebuild\texcache_warm.
3. Remove artificial waits found; gates; notes/loading.md.

## Findings / traps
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
