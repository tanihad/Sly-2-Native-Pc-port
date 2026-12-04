# wip: prepall - "Prepare all levels" in the Options menu

**Goal**: one Options entry that builds every level's Reimagined AI textures ahead of time (no builds while playing),
in the background, resumable, cancellable, with progress + estimates; cache key/format unchanged (x4plus-v3).

**Status**: in progress

## Design (decided 2026-12-04)
- Texture lists can only come from the engine drawing each level (no disc parser: notes/reimagined.md). So a **census
  child**: the game exe starts itself (env PS2_PREPARE=<parent pid>, PS2_HEADLESS, PS2_AUDIO_NULL, own scratch
  PS2_USER_DIR = <cache>\prepare\run, PS2_AI_CACHE_DIR = the parent's x4plus-v3 dir, PS2_ISO = the parent's disc),
  below-normal priority, no input, 30 fps, small present size. It loads every world from the title (warp.c REQ_WORLD;
  VERIFIED: w<world> loads straight from the title with an EMPTY memory card - build\exp\t1), presses X / sweeps the
  camera (the prototype's pad cycle), writes the level lists (levels\w<N>.bin, merged) and, net OFF, exports the source
  texels of every listed texture without a cache file as <cache>\prepare\src\<key>.src. Progress: <cache>\prepare\
  progress.txt ("done w<N> <listed> <exported>" per world; resumes by skipping done worlds).
- **Parent builds** the exported sources with its own net in spare GPU time (the existing per-frame budget = the same
  path as cold-cache play), saves cache files as usual, deletes the .src. GPU-heavy work stays under the parent's frame
  budget -> smooth by construction; the child only renders a small cheap picture.
- 41 worlds: 0, 2-15, 17, 19-43 (warp_tasks.txt start worlds).
- Menu: Graphics page, "Prepare all levels" (Reimagined + Enhanced textures only), value "12 of 41 levels" /
  "Preparing 12 of 41" / "All levels ready"; confirm dialog with time + disk estimate; Stop dialog; toast when done.
- State "wanted" persisted in <cache>\prepare\state.txt (continues at the next start until done).

## Done
- (nothing committed yet)

## Next
1. gpu_tex_ai.h: PS2_AI_CACHE_DIR; export mode (child); src feeding (parent); .tmp names with the pid.
2. runtime/prepare.c: child driver (worlds, pad, progress) + parent manager (spawn, job object, restart, status).
3. menu.c/menu_draw.c/menu_game.c: row, dialogs, toast, status.
4. Tests: correctness run on 3-5 worlds; frame times preparing on/off (GPU lock!); gates.

## Findings / traps
- The worktree has no tools/: use `. C:\Users\tanih\Projects\sly2-decomp\scripts\env.ps1` (git, clang).
- Release build: build_game.py --release --out build\rel, ~3.5 min.
