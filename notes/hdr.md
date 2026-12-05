# HDR output (branch next/hdr, 2026-12-04)

Owner's queue item 3: HDR output for HDR monitors. Code: `runtime/gpu/gpu_hdr.h` (presenter side, included by
gpu_present.c), `runtime/gpu/gpu_hdr_mft.h` (the HUD mask of modern frames, included by gpu_exec_mft.h),
`runtime/gpu/shaders/present.hlsl` (`HDR=1..3` permutations of `ps_resample`, `ps_hdr_encode`), `shaders/hdr.hlsl`
(`ps_hdr_mask`). Settings: `[display] hdr`, `hdr_paper_white`, `hdr_peak` (notes/settings.md). Menu: Options > Display >
HDR / HDR brightness / HDR peak brightness.

## When it is on

`[display] hdr = on` (the default) **and** Windows' "Use HDR" is on for the display the game's window is on. Then the
swap chain is switched to HDR10 (R10G10B10A2_UNORM, ST.2084, BT.2020; `PS2_HDR_FORMAT=scrgb`: R16G16B16A16_FLOAT,
linear BT.709) and every picture is presented in HDR. In every other case nothing changes: the swap chain is created and
kept exactly as before (R8G8B8A8_UNORM, no colour-space call), no HDR pass runs, the pictures are byte-identical (all 344
existing shaders compile to the same DXBC: `scripts/shader_blobs_cmp.py`). With HDR off in the settings but Windows HDR
on, Windows composes the SDR picture at its SDR content brightness, as before.

Decision for the default (the task: "off unless HDR-capable and Windows HDR on - then decide sensibly"): **on**, i.e. HDR
whenever Windows' HDR is on for the game's display. A player who turned Windows HDR on wants HDR content; the picture's
normal range is shown at Windows' own SDR content brightness (the same brightness as the desktop and as the game in SDR),
so nothing gets darker or brighter except highlights.

## Detection (a thread of its own, nothing on the render thread)

`hd_main` wakes every 500 ms: `MonitorFromWindow` (the window moved to another monitor), `IDXGIFactory1::IsCurrent`
(false after any display change, including Windows' HDR switch) and every 2 s (Windows' SDR content brightness slider
changes without making the factory stale). Then it searches **every adapter's** outputs for the window's monitor
(`IDXGIOutput6::GetDesc1`: colour space G2084 = Windows HDR on; Min / Max / MaxFullFrame luminance) - on a laptop with two
GPUs the built-in screen belongs to the integrated GPU's adapter while the game renders on the high-performance one (1.1.1's
adapter choice, `gpu_adapter.h`, is untouched). `DisplayConfigGetDeviceInfo` (the path whose source GDI name is the
output's) gives `advancedColorSupported` and the SDR white level. The result is published with a version counter; the
render thread compares the counter at each present (one atomic read) and switches when the decision changes:

- to HDR: `ResizeBuffers(…, HDR format)` + `IDXGISwapChain3::CheckColorSpaceSupport` / `SetColorSpace1`;
- back: `ResizeBuffers(R8G8B8A8_UNORM)` + `SetColorSpace1(G22_NONE_P709)` (a new swap chain's state);
- a failure (format or colour space refused) goes back to SDR and is not retried until the display state changes; device
  loss as before (`gpu_rt.lost`, the device is recreated, HDR re-enabled at the next present).
- window resize keeps the format (`DXGI_FORMAT_UNKNOWN`); the colour space is set again after it.

Log lines: `[gpu] hdr: display \\.\DISPLAY1: Windows HDR is ON (peak 600 nits, ...)`, `[gpu] hdr: ON`,
`[gpu] hdr: HDR10, white 240 nits, highlights up to 600 nits (...)`, `[gpu] hdr: off (Windows HDR is off for this display)`.

**This PC** (the owner's 2560 x 1440 165 Hz monitor, `\\.\DISPLAY1` on the RTX 4060 Ti): `advancedColorSupported = 1`
(the display can do HDR), Windows HDR **off** (colour space G22), reported peak 240 nits (the SDR mode's value), SDR white
80 nits. So today the game runs in SDR on it, unchanged. Nothing was changed in Windows.

## The picture in HDR

Values in the HDR passes are "extended gamma": g = L^(1/2.2), L = linear light relative to the paper white. Every value
the expansion leaves alone is exactly the SDR picture's value, so the resample filters (Lanczos / Catmull-Rom / point at
1:1) behave exactly as in SDR. The last pass encodes for the swap chain: L x paper (nits), BT.709 -> BT.2020, ST.2084
(or scRGB: L x paper / 80).

- **The game's normal range, HUD, menus, movies, loading screens, Retro / Reference pictures**: the SDR value at the paper
  white (`hdr_paper_white`, default auto = Windows' SDR content brightness; 200 nits if unknown). The SDR picture's
  transfer is gamma 2.2 (what an SDR monitor shows; `PS2_HDR_EOTF=srgb` for the piecewise sRGB curve Windows uses for SDR
  desktop content - lifts the darks slightly).
- **Highlights of the game's 3D** (modern frames, Faithful and Reimagined): measure m = luminance mixed half with the
  brightest channel (linear); above the knee (0.6) the light is multiplied by 1 + (peak / paper - 1) t^2.5,
  t = (m - 0.6) / 0.4 - hue kept, pure white reaches the peak (`hdr_peak`, default auto = the display's MaxLuminance).
  That is a classic inverse tone map: lamps, windows, the moon, bulbs, Reimagined's glow / rim / specular highlights and
  bright sky go above the paper white; everything below ~0.6 linear (~0.79 in SDR values) stays exactly as in SDR.
- **HUD protection** (gpu_hdr_mft.h): the game draws its HUD in phase B over the 3D's picture and then (its motion blur,
  the default "modern" filters) blends the previous picture over everything. Per game frame the phase-B draws on its
  colour target that are neither post passes nor full-screen (fades, tints, the blur) are the HUD; just before the first
  of them the HUD draws' rectangles (bounding boxes, merged to at most 8) are copied, after them (before the following post
  pass, else at the PRESENT) `ps_hdr_mask` marks in those rectangles every pixel the HUD changed and that is not just a
  uniform darkening of the scene (a fade, a dark translucent panel). Mask pixels are never expanded. A frame without HUD
  draws gets an all-zero mask. Pictures that are not modern frames have no mask: all at the paper white.
- **Options menu, frame counter, screenshots**: drawn by menu_overlay.c into an extended-gamma composite (RGBA16F, only
  while it draws something), then encoded - at the paper white. Screenshots in HDR are SDR PNGs (highlights clipped).

Order of the game's phase-B ops (ep1 hub, `PS2_HDR_OPLOG`): `| C M C D(full-screen, RGB) D(HUD ...) P(motion blur) X` -
the blur is the last op before the PRESENT, after the HUD, so the mask has to be made before it.

## Switches (tests; not in the menu)

`PS2_HDR=0|1` (wins over the setting: the kill switch), `PS2_HDR_PAPER` / `PS2_HDR_PEAK` (nits), `PS2_HDR_FORMAT=hdr10|scrgb`,
`PS2_HDR_EOTF=srgb`, `PS2_HDR_SCENE=0` (no expansion: the whole picture at the paper white), `PS2_HDR_KNEE` (0.6),
`PS2_HDR_POW` (2.5), `PS2_HDR_SATW` (0.5), `PS2_HDR_DBG=1` (HUD pixels magenta, expanded pixels green), `PS2_HDR_LOG=1`,
`PS2_HDR_HEADLESS=<paper>:<peak>[:scrgb]` (a headless run presents as to an HDR display - measurements),
`PS2_HDR_DUMP=<dir>` + `PS2_HDR_DUMP_AT=<vblank>:<n>[:<stride>]` (hdr_N.pfm nits, sdr_N.ppm the picture, mask_N.pgm,
out_N.ppm the same present in SDR; `scripts/hdr_check.c` checks them), `PS2_HDR_FORCE=1` + `PS2_HDR_TOGGLE=<n>` (windowed:
the display taken as in HDR mode, HDR on / off every n presents - the switch under stress), `PS2_HDR_OPLOG=<vblank>:<n>`
(+ `PS2_HDR_OPLOG_B=1`: a modern frame's op order), in-run A/B (headless) `PS2_GPU_AB=<n> PS2_GPU_AB_R8=16384` (SDR in A
phases, HDR in B), `PS2_GFX_STRESS` action `h` (HDR on <-> off).

## Verification

No HDR monitor in HDR mode here, so everything is checked numerically: headless runs with `PS2_HDR_HEADLESS` present
into an offscreen target in the swap chain's HDR format, `PS2_HDR_DUMP` reads it back as nits and `scripts/hdr_check.c`
compares it pixel by pixel with (a) the same picture presented through the SDR passes (`out_N.ppm`, the overlay
included) and (b) the picture itself with its HUD mask (`sdr_N.ppm`, `mask_N.pgm`) where it is shown 1:1.

| run | scene | result |
|---|---|---|
| dump2: HDR10, white 200, peak 1000, Reimagined, motion blur on | ep1 safehouse + hub, 4 dumps | PASS: black 0.000 nits; every unexpanded pixel = 200 x SDR light (worst 2.1 %: 10-bit PQ through BT.2020); 0.3-1.7 % of the pixels expanded (largest gain 4.8, max 947 nits); HUD (25 k pixels: the "Press X to play as Sly" ticker - text, button, arrows exactly) max 41 nits, 0 above the paper white; 0 pixels darker than SDR |
| v1: HDR10 200 / 1000, Reimagined, blur on, frame counter on (composite path) | title (grid picture 2048 x 1344 resampled), Paris night cut-scene | PASS: title = the SDR present to the code value, SDR white -> 199.2 nits, 0 expanded; night: only the moon expanded (up to 792 nits), letterbox 0 nits, frame counter at the paper white |
| v2: scRGB 250 / 600, Faithful, blur off | ep2 hub (grid frames in this run) | PASS: 5 dumps equal to the SDR present (0 off), no expansion without a mask |

Expanded in the hub (false-colour views, local only): the theatre sign's bulbs, the moon, Reimagined's rim / specular
highlights on the gang, the cane, a lit screen; HUD and menu pixels never.

Windowed (the real swap chain, this PC's SDR desktop, 1280 x 720 window, silent): default settings -> detection "HDR
capable, Windows HDR is off", swap chain untouched; `PS2_HDR_FORCE=1 PS2_HDR_FORMAT=scrgb PS2_HDR_TOGGLE=45` -> 72
switches SDR <-> HDR (ResizeBuffers + SetColorSpace1) while presenting, 0 failures, no device loss; forced HDR10 on the
SDR desktop: accepted (DXGI reports the colour space presentable; DWM converts).

Not testable here: a real HDR display (the owner's monitor can do HDR, Windows HDR is off), moving the window between an
HDR and an SDR monitor (one monitor) and switching Windows HDR while running (no system changes allowed). The code path for
both is the same as the toggle stress (detection thread -> version -> ResizeBuffers / colour space).

## Cost (RTX 4060 Ti, the owner's settings: 2560 x 1440, 100 %, MSAA 2x, thin outlines, Reimagined, 165 fps; ep1 hub)

In-run A/B (headless, `PS2_GPU_AB=600 PS2_GPU_AB_R8=16384 PS2_HDR_HEADLESS=200:1000`: SDR in A phases, HDR10 in B;
`PS2_GPU_PROF=1` for the passes). The PC was shared with other jobs' game runs the whole time, so whole-frame times
wander by several ms between phases; the per-pass numbers are the reliable ones:

| | SDR (A) | HDR10 (B) |
|---|---|---|
| present passes (GPU, profile) | 0.447 ms | 0.544 ms (first B window; same-load categories equal) |
| HUD snapshot + mask (`hdr-mask`) | - | 0.005 ms |
| present (frame stats, 3 runs) | 0.21 / 0.24 / 0.29 ms | 0.33 / 0.33 / 0.32 ms (scRGB: +0.08..0.10 ms) |

HDR on: about **+0.1 ms** per picture (the expansion skips every pixel below the knee before any pow; the encode is the
rest). HDR off: **0** - no pass, no resource, the SDR shaders byte-identical; the render thread only reads one counter per
present; the display thread wakes every 500 ms.

## Gates (code of this branch's last code commit)

run_tests 16/16; unit suites all pass (menu 463 checks incl. the new hdr keys / template test, window 647, gs-hw, ...;
`shot` failed while the PC was loaded - the same with main's own exe: the screenshot at pad frame 300 is still the black
boot picture - and passed on a quieter retry); r2_sweep Faithful (ep1, ep3, m2_boardroom tfo, tfb, mf) 9/9 and Reimagined
(PS2_TEX_AI=1 PS2_REIMAGINE=1: ep1, m2_boardroom tfo, mf) 4/4 (m2_boardroom tfo: NO DATA twice under load - the dump
window not reached in the run's time - PASS on the retry); gpu_diff_all mixed S=1 28/28; m9_exact S1 + S3 -Game 56/56 identical (base:
main's build\gpu_diff_mixed_s1\gs_replay.exe); all 344 existing shaders byte-identical (scripts/shader_blobs_cmp.py);
reim_stability_gate warm PASS (orbit 1.055x, trees 1.046x) and -Cold PASS (0.999x, 1.028x), no world-matrix flips;
gfx_stress_gate -Cold PASS (1221 changes, 0 crashes) + an HDR stress run (`-Actions lhqhsh -Extra PS2_HDR_HEADLESS=200:1000`:
489 changes, half of them HDR on / off, 0 crashes); windowed toggle stress 72 swap-chain switches, 0 failures.
