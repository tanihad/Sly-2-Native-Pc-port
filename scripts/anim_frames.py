"""(animsmooth) Frame-time / pacing summary of a motion-probe run (runtime/anim_probe.c, notes/frame-rate.md "Smooth
motion above 60 fps").

    python scripts/anim_frames.py <run dir> [--from S] [--json]

Reads <dir>/frames.csv (PS2_ANIM_PROBE_CSV: one line per game frame when its DMA chain is written: wall ms, game t, dt,
VBlank count, QPC ms) and, if present, <dir>/present.txt (PS2_PRESENT_TRACE). Prints:
  - game frames per second; the game's dt (median / p1 / p99 / p99.9 / max);
  - hitches: a frame whose dt is > 1.35 x the median of its 16 neighbours (+ the time between hitches: periodic ones);
  - presents: Present-call intervals; latency VBlank -> Present call and its frame-to-frame change;
  - motion error: what a viewer sees on a variable-refresh display - each picture is shown at its Present call, its
    content advanced by the game's dt of the frame before it (the probe measured that lag: rates match dt of n-1);
    error_n = (present_n - present_{n-1}) - dt_{n-1}: p50 / p99 of |error| (0 = perfectly even motion).
"""
import json
import statistics
import sys


def pct(v, p):
    if not v:
        return 0.0
    s = sorted(v)
    k = min(len(s) - 1, max(0, int(round(p / 100.0 * (len(s) - 1)))))
    return s[k]


def load_csv(path):
    import csv
    return list(csv.DictReader(open(path)))


def main():
    a = sys.argv[1:]
    d = a[0]
    t0 = float(a[a.index("--from") + 1]) if "--from" in a else 0.0
    rows = load_csv(d + "/frames.csv")
    rows = [r for r in rows if float(r["ms"]) >= t0 * 1000.0]
    if len(rows) < 20:
        print("anim_frames: too few frames")
        return
    ms = [float(r["ms"]) for r in rows]
    dt = [float(r["dt"]) * 1000.0 for r in rows]
    span = (ms[-1] - ms[0]) / 1000.0
    out = {"frames": len(rows), "fps": (len(rows) - 1) / span if span > 0 else 0, "dt_med": pct(dt, 50), "dt_p1": pct(dt, 1),
           "dt_p99": pct(dt, 99), "dt_p999": pct(dt, 99.9), "dt_max": max(dt)}
    hit = []
    for i in range(8, len(dt) - 8):
        m = statistics.median(dt[i - 8:i] + dt[i + 1:i + 9])
        if dt[i] > 1.35 * m and dt[i] - m > 1.0:
            hit.append(ms[i])
    out["hitches"] = len(hit)
    out["hitches_per_s"] = len(hit) / span if span > 0 else 0
    gaps = [round(hit[i] - hit[i - 1]) for i in range(1, len(hit))]
    out["hitch_gap_med"] = pct(gaps, 50) if gaps else 0
    pres = []
    try:
        for line in open(d + "/present.txt"):
            if line.startswith("p "):
                f = line.split()
                pres.append((int(f[1]), float(f[2]), float(f[6])))
    except OSError:
        pass
    if pres and "qpc_ms" in rows[0]:
        q0, q1 = float(rows[0]["qpc_ms"]), float(rows[-1]["qpc_ms"])
        pres = [p for p in pres if q0 <= p[1] <= q1 + 200]
        pc = [p[2] for p in pres]
        piv = [pc[i] - pc[i - 1] for i in range(1, len(pc))]
        lat = [p[2] - p[1] for p in pres]
        dl = [abs(lat[i] - lat[i - 1]) for i in range(1, len(lat))]
        out.update({"present_iv_med": pct(piv, 50), "present_iv_p99": pct(piv, 99), "lat_med": pct(lat, 50),
                    "lat_change_p50": pct(dl, 50), "lat_change_p99": pct(dl, 99)})
        # motion error: game frames <-> presents in order (one picture per game frame above 60): pair each present with
        # the last frame built before its VBlank was raised
        qs = [float(r["qpc_ms"]) for r in rows]
        # which game frame a picture shows is not known exactly (the pipeline's depth varies): pair each present with the last
        # frame built before its VBlank, then try content offsets -4..+4 frames and keep the one that fits best (smallest p99)
        idx = []
        j = 0
        for (v, vb, call) in pres:
            while j + 1 < len(qs) and qs[j + 1] <= vb:
                j += 1
            idx.append(j if qs[j] <= vb else -1)
        best = None
        for k in range(-4, 5):
            err = []
            for n in range(1, len(pres)):
                i0, i1 = idx[n - 1], idx[n]
                if i0 < 0 or i1 != i0 + 1 or i1 - 1 + k < 0 or i1 - 1 + k >= len(dt):
                    continue
                err.append(abs((pres[n][2] - pres[n - 1][2]) - dt[i1 - 1 + k]))
            if len(err) > 20 and (best is None or pct(err, 99) < best[1]):
                best = (k, pct(err, 99), pct(err, 50), len(err))
        if best:
            out.update({"motion_err_p50": best[2], "motion_err_p99": best[1], "paired": best[3], "lag": best[0]})
    if "--json" in a:
        print(json.dumps(out))
        return
    print("frames %d over %.1f s: %.1f game frames/s" % (out["frames"], span, out["fps"]))
    print("game dt ms: median %.2f  p1 %.2f  p99 %.2f  p99.9 %.2f  max %.2f" % (out["dt_med"], out["dt_p1"], out["dt_p99"], out["dt_p999"], out["dt_max"]))
    print("hitches (dt > 1.35 x local median): %d = %.2f/s; time between them: median %s ms; first: %s" % (
        out["hitches"], out["hitches_per_s"], out["hitch_gap_med"], " ".join(str(g) for g in gaps[:30])))
    if "present_iv_med" in out:
        print("present interval ms: median %.2f p99 %.2f; latency VBlank -> Present %.1f ms (change frame to frame: p50 %.2f p99 %.2f)" % (
            out["present_iv_med"], out["present_iv_p99"], out["lat_med"], out["lat_change_p50"], out["lat_change_p99"]))
        print("motion error |present interval - content dt| ms: p50 %.2f p99 %.2f (%d pictures, content offset %d)" % (
            out.get("motion_err_p50", 0), out.get("motion_err_p99", 0), out.get("paired", 0), out.get("lag", 0)))


if __name__ == "__main__":
    main()
