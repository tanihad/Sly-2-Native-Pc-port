# animsmooth: silky character / object motion at 165 Hz

**Goal**: at high refresh (owner: 165 Hz, frame_rate unlimited) motion looks smooth: find what steps or judders above
60 fps (poses, camera, particles, UV / texture animation, pacing), fix at the source, gameplay timing unchanged.

Status: in progress (branch next/animsmooth from main 8cd7f3b, worktree sly2-worktrees\animsmooth).

## Done
- Read notes (frame-rate.md etc.). Owner's last log (11/7): VRR off in the driver, display fixed 165.08 Hz.

## In progress
- Release build build\rel; probe design (VIF1 chain walk per game frame, per-item change flags).

## Next
1. Probe (runtime/anim_probe.c, PS2_ANIM_PROBE): per game frame, walk the VIF1 chain, hash per-frame uploads keyed by
   the next CALL target + occurrence and VU destination; per item: changed / repeated vs previous frame; find steppers.
2. Measure ep1 / ep3 / ep5 hubs + m8 boss at unlimited, owner's settings; frame-time distribution.
3. Fix steppers; pacing check.
4. Gates, notes/frame-rate.md section.

## Findings / traps
- Worktree has no tools/: dot-source C:\Users\tanih\Projects\sly2-decomp\scripts\env.ps1 for git / clang, then cd here.
