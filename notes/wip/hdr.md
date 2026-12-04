# WIP: HDR output (branch next/hdr, worktree sly2-worktrees\hdr, from main 51d47d9)

**Goal**: HDR display mode (scRGB FP16 / HDR10 flip-model swap chain), detection via IDXGIOutput6, Options entries
(HDR Auto/On/Off, paper white, peak), inverse tone mapping that keeps the look (HUD/menus/movies at paper white,
highlights extended), SDR byte-identical when off, settings persisted, graceful monitor / Windows-HDR changes.

**Status**: in progress

## Done
- Read notes; design below.

## Design (decided)
- Swap chain stays exactly as today while HDR is not active (R8G8B8A8, no SetColorSpace1 call).
- HDR active: ResizeBuffers to R16G16B16A16_FLOAT + SetColorSpace1(RGB_FULL_G10_NONE_P709) (scRGB; PS2_HDR_FORMAT=hdr10:
  R10G10B10A2 + G2084_NONE_P2020). Back to SDR = ResizeBuffers R8G8B8A8 + G22_NONE_P709.
- Detection (render thread): cached IDXGIFactory1, IsCurrent() every 500 ms + MonitorFromWindow change -> re-enumerate
  all adapters' outputs (dual-GPU laptops: the screen can be on the iGPU's adapter), IDXGIOutput6::GetDesc1 (ColorSpace
  G2084 = Windows HDR on, Max/MaxFullFrame luminance), SDR white level via DisplayConfigGetDeviceInfo(SDR_WHITE_LEVEL).
- HUD protection: modern frames (MFT) only: at the 2D point (before the HUD draws) a snapshot S of the scene picture per
  display target; at present F (final picture) vs S: unchanged (or uniformly darkened: fades) -> scene pixel, highlights
  expanded; else HUD/menu -> paper white. Non-MFT frames, movies, sw pictures: whole picture at paper white.
- Expansion: linear (gamma 2.2) value, measure m = mix(luma, max channel), above a knee -> gain up to peak/paper.
- Overlay (Options menu, fps counter): composite in a FP16 gamma-domain target, then encode; when the overlay draws
  nothing, the vertical resample encodes straight into the back buffer.

## Next
1. Build baseline; find where the 2D mark / post passes sit in a frame.
2. gpu_hdr.h (detection, state, swap chain switch, snapshots, passes) + shaders.
3. settings rows, gfx.c apply, menu rows, unit tests.
4. Numeric verification (dumps), toggling/monitor-change handling, gates.

## Findings / traps
- worktree has no tools\: use C:\Users\tanih\Projects\sly2-decomp\tools (git, llvm-mingw).
