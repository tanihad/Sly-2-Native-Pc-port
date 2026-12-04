"""(chars) Character textures under different AI upscalers / prefilters: numbers and a contact sheet (notes/reimagined.md
"Smoother characters", part B). Standard library only (no numpy / PIL in the venv).

    python -I scripts/char_tex_eval.py <dump dir> <out dir> name=<dir>[:<suffix>] [name=<dir>[:<suffix>] ...] [--n 24]

<dump dir>: a PS2_TEX_DUMP run's textures\\dump (sources <hash>.png, chars.txt = the hashes skinned sub-batches used).
Each variant: <dir>\\<hash><suffix>.png at 4x (any size: point-resampled to 4x the source). Per texture and variant:
  fid    PSNR of the 4x4 box-downscale against the source (opaque texels): the art kept (colours, shapes)
  sharp  mean luma gradient / that of the source's bilinear 4x: crispness
  ring   share of pixels outside the 3x3 source neighbourhood's luma range by > 8: halos, over / undershoot
  noise  mean luma std inside 4x4 blocks over flat source areas (3x3 range <= 6): grain / dither left or added
  hf     mean |luma - its 3x3 box| : fine detail present
Prints the medians per variant and writes <out>\\sheet_<k>.png (rows: textures; columns: source (nearest 4x), variants).
"""
import os
import struct
import sys
import zlib
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from ai_textures import read_rgba, write_png   # noqa: E402  (pure-Python PNG)


def luma(rgba, n):
    return [(rgba[i * 4] * 299 + rgba[i * 4 + 1] * 587 + rgba[i * 4 + 2] * 114) / 1000.0 for i in range(n)]


def resample(w, h, rgba, W, H):
    if (w, h) == (W, H):
        return rgba
    out = bytearray(W * H * 4)
    for y in range(H):
        sy = min(h - 1, y * h // H)
        for x in range(W):
            sx = min(w - 1, x * w // W)
            o, s = (y * W + x) * 4, (sy * w + sx) * 4
            out[o:o + 4] = rgba[s:s + 4]
    return out


def bilinear_luma(w, h, L, W, H):
    out = [0.0] * (W * H)
    for y in range(H):
        fy = (y + 0.5) * h / H - 0.5
        y0 = max(0, min(h - 1, int(fy // 1)))
        y1 = min(h - 1, y0 + 1)
        ty = min(1.0, max(0.0, fy - y0))
        for x in range(W):
            fx = (x + 0.5) * w / W - 0.5
            x0 = max(0, min(w - 1, int(fx // 1)))
            x1 = min(w - 1, x0 + 1)
            tx = min(1.0, max(0.0, fx - x0))
            a = L[y0 * w + x0] * (1 - tx) + L[y0 * w + x1] * tx
            b = L[y1 * w + x0] * (1 - tx) + L[y1 * w + x1] * tx
            out[y * W + x] = a * (1 - ty) + b * ty
    return out


def grad(W, H, L):
    s = 0.0
    for y in range(H - 1):
        r = y * W
        for x in range(W - 1):
            i = r + x
            s += abs(L[i + 1] - L[i]) + abs(L[i + W] - L[i])
    return s / max(1, (W - 1) * (H - 1))


def metrics(w, h, src, var):
    W, H = 4 * w, 4 * h
    n = w * h
    Ls = luma(src, n)
    v = resample(*var, W, H)
    Lv = luma(v, W * H)
    # fid
    se, cnt = 0.0, 0
    for y in range(h):
        for x in range(w):
            if src[(y * w + x) * 4 + 3] < 250:
                continue
            for c in range(3):
                s = 0
                for yy in range(4):
                    o = ((4 * y + yy) * W + 4 * x) * 4 + c
                    s += v[o] + v[o + 4] + v[o + 8] + v[o + 12]
                d = s / 16.0 - src[(y * w + x) * 4 + c]
                se += d * d
            cnt += 3
    import math
    fid = 99.0 if cnt == 0 or se == 0 else 10 * math.log10(255.0 * 255.0 / (se / cnt))
    # sharp
    gb = grad(W, H, bilinear_luma(w, h, Ls, W, H))
    sharp = grad(W, H, Lv) / max(gb, 1e-6)
    # ring / noise per source texel
    ring = 0
    nz, nzc = 0.0, 0
    for y in range(h):
        for x in range(w):
            lo, hi = 1e9, -1e9
            for dy in (-1, 0, 1):
                for dx in (-1, 0, 1):
                    q = Ls[min(h - 1, max(0, y + dy)) * w + min(w - 1, max(0, x + dx))]
                    lo, hi = min(lo, q), max(hi, q)
            vals = [Lv[(4 * y + yy) * W + 4 * x + xx] for yy in range(4) for xx in range(4)]
            ring += sum(1 for q in vals if q < lo - 8 or q > hi + 8)
            if hi - lo <= 6:
                m = sum(vals) / 16.0
                nz += (sum((q - m) * (q - m) for q in vals) / 16.0) ** 0.5
                nzc += 1
    # hf
    hf = 0.0
    for y in range(1, H - 1):
        r = y * W
        for x in range(1, W - 1):
            i = r + x
            b = (Lv[i - W - 1] + Lv[i - W] + Lv[i - W + 1] + Lv[i - 1] + Lv[i] + Lv[i + 1] + Lv[i + W - 1] + Lv[i + W] + Lv[i + W + 1]) / 9.0
            hf += abs(Lv[i] - b)
    hf /= max(1, (W - 2) * (H - 2))
    return {'fid': fid, 'sharp': sharp, 'ring': ring / (W * H) * 100.0, 'noise': nz / max(1, nzc), 'hf': hf}


def main():
    a = [x for x in sys.argv[1:] if not x.startswith('--')]
    nsheet = 24
    if '--n' in sys.argv:
        nsheet = int(sys.argv[sys.argv.index('--n') + 1])
        a = [x for x in a if x != str(nsheet)]
    dump, out = Path(a[0]), Path(a[1])
    out.mkdir(parents=True, exist_ok=True)
    vars_ = []
    for spec in a[2:]:
        name, rest = spec.split('=', 1)
        d, sfx = (rest.rsplit(':', 1) + [''])[:2] if ':' in rest[2:] else (rest, '')
        vars_.append((name, Path(d), sfx))
    hashes = []
    for line in (dump / 'chars.txt').read_text().split():
        if line not in hashes and (dump / (line + '.png')).exists():
            hashes.append(line)
    rows, res = [], {v[0]: [] for v in vars_}
    for hsh in hashes:
        w, h, src = read_rgba(dump / (hsh + '.png'))
        if w * h < 64:
            continue
        vs = []
        for name, d, sfx in vars_:
            p = d / (hsh + sfx + '.png')
            if not p.exists():
                break
            vs.append((name, read_rgba(p)))
        if len(vs) != len(vars_):
            continue
        for name, var in vs:
            res[name].append(metrics(w, h, src, var))
        rows.append((hsh, w, h, src, vs))
        print(f'{hsh} {w}x{h}: ' + '; '.join(f'{n} ' + ' '.join(f'{k} {v:.2f}' for k, v in res[n][-1].items()) for n, _ in vs), flush=True)
    print(f'{len(rows)} character textures (of {len(hashes)} listed) with every variant')
    for name, _, _ in vars_:
        r = res[name]
        if not r:
            continue
        med = {k: sorted(m[k] for m in r)[len(r) // 2] for k in r[0]}
        print(f'{name:>14}: ' + '  '.join(f'{k} {v:.3f}' for k, v in med.items()))
    # contact sheets: 6 rows each, columns = source (nearest 4x) + variants, every cell 256 x 256
    C = 256
    for k in range(0, min(nsheet, len(rows)), 6):
        part = rows[k:k + 6]
        cols = 1 + len(vars_)
        Wd, Hd = cols * C, len(part) * C
        img = bytearray(Wd * Hd * 3)
        for r, (hsh, w, h, src, vs) in enumerate(part):
            cells = [(w, h, src)] + [var for _, var in vs]
            for c, (cw, ch, px) in enumerate(cells):
                sc = resample(cw, ch, px, C, C)
                for y in range(C):
                    o = ((r * C + y) * Wd + c * C) * 3
                    for x in range(C):
                        i = (y * C + x) * 4
                        img[o + 3 * x:o + 3 * x + 3] = sc[i:i + 3]
        write_png(out / f'sheet_{k // 6}.png', Wd, Hd, img, 3)
    print('columns: source, ' + ', '.join(v[0] for v in vars_))


if __name__ == '__main__':
    main()
