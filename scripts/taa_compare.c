/* (upscale) Edge quality and ghosting of anti-aliasing modes against a supersampled reference (notes/taa.md "Measuring").
 * Three runs of the same deterministic path (PS2_FRAME_DT_FIXED, anchored pad script) dumped as BMPs (PS2_DUMP_BMP=1):
 * the reference (e.g. render scale 200 % + MSAA 4x, no TAA), mode A (e.g. MSAA 2x) and mode B (e.g. TAA + MSAA 2x).
 * The k-th pictures of the three directories (sorted by name: the runs' VBlank numbers differ by a few) are compared pixel by
 * pixel on luma (0..255):
 *   err       mean |X - ref| over all pixels (the region), and over the reference's edge pixels (3 x 3 luma range > 24)
 *   p99       the 99th percentile of |X - ref|
 *   worse     the share of pixels where B is worse than A by more than 24 (smear / ghost trails B adds), and A than B
 *   ghost     mean of max(0, |B - ref| - |A - ref| - 8) (what B adds beyond A's error; trails behind moving characters)
 *   shimmer   mean |e(t) - e(t-1)| of the signed error e = X - ref per pixel, all pixels and the reference's edge pixels: an
 *             error that changes from picture to picture (crawling / flickering edges) - a steady error (softness) adds none
 *   taa_compare <ref dir> <A dir> <B dir> [top share left out (0.12: the HUD)] [region "x0,y0,x1,y1" shares] [skip first N]
 */
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <math.h>
#include <windows.h>

static uint8_t* read_luma(const char* path, int* ow, int* oh) {
    FILE* f = fopen(path, "rb");
    if (!f) return NULL;
    uint8_t hd[54];
    if (fread(hd, 1, 54, f) != 54 || hd[0] != 'B' || hd[1] != 'M' || hd[28] != 32) { fclose(f); return NULL; }
    int32_t w, h; uint32_t off;
    memcpy(&off, hd + 10, 4); memcpy(&w, hd + 18, 4); memcpy(&h, hd + 22, 4);
    int flip = h > 0;
    if (h < 0) h = -h;
    if (w <= 0 || h <= 0 || w > 16384 || h > 16384) { fclose(f); return NULL; }
    fseek(f, (long)off, SEEK_SET);
    uint8_t* row = malloc((size_t)w * 4);
    uint8_t* L = malloc((size_t)w * h);
    for (int y = 0; y < h; y++) {
        if (fread(row, 4, (size_t)w, f) != (size_t)w) { free(row); free(L); fclose(f); return NULL; }
        uint8_t* d = L + (size_t)(flip ? h - 1 - y : y) * w;
        for (int x = 0; x < w; x++) d[x] = (uint8_t)((54 * row[4 * x + 2] + 183 * row[4 * x + 1] + 19 * row[4 * x]) >> 8);
    }
    free(row);
    fclose(f);
    *ow = w; *oh = h;
    return L;
}

static int cmp(const void* a, const void* b) { return strcmp(*(char* const*)a, *(char* const*)b); }
static uint64_t file_hash(const char* path) {   /* (FNV-1a over every 16th byte: a VBlank that repeated the last picture) */
    FILE* f = fopen(path, "rb");
    if (!f) return 0;
    static uint8_t buf[1 << 20];
    uint64_t h = 1469598103934665603ull;
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0) for (size_t i = 0; i < n; i += 16) { h ^= buf[i]; h *= 1099511628211ull; }
    fclose(f);
    return h;
}
static char** list(const char* dir, int* n) {
    char pat[1024];
    snprintf(pat, sizeof pat, "%s\\frame_*.bmp", dir);
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pat, &fd);
    *n = 0;
    if (h == INVALID_HANDLE_VALUE) return NULL;
    char** names = NULL; int cap = 0;
    do {
        if (*n == cap) { cap = cap ? cap * 2 : 256; names = realloc(names, cap * sizeof *names); }
        names[(*n)++] = _strdup(fd.cFileName);
    } while (FindNextFileA(h, &fd));
    FindClose(h);
    qsort(names, *n, sizeof *names, cmp);
    /* repeated pictures (VBlanks without a new game frame) left out: the runs repeat at different VBlanks */
    int m = 0; uint64_t last = 0;
    for (int i = 0; i < *n; i++) {
        char p[1200];
        snprintf(p, sizeof p, "%s\\%s", dir, names[i]);
        uint64_t hh = file_hash(p);
        if (i && hh == last) continue;
        last = hh;
        names[m++] = names[i];
    }
    if (m < *n) printf("%s: %d repeated pictures left out\n", dir, *n - m);
    *n = m;
    return names;
}

/* the offset (-3..3) of the test run's pictures against the reference's that matches best (runs drift by a VBlank or two) */
static int align(const char* rd, char** L0, int n0, const char* td, char** L1, int n1) {
    int best = 0; double be = 1e30;
    for (int off = -3; off <= 3; off++) {
        double e = 0; int c = 0;
        for (int k = 10; k < n1 - 10 && k < n0 - 10; k += 12) {
            if (k + off < 0 || k + off >= n0) continue;
            char p0[1200], p1[1200];
            snprintf(p0, sizeof p0, "%s\\%s", rd, L0[k + off]);
            snprintf(p1, sizeof p1, "%s\\%s", td, L1[k]);
            int w0, h0, w1, h1;
            uint8_t *R = read_luma(p0, &w0, &h0), *T = read_luma(p1, &w1, &h1);
            if (R && T && w0 == w1 && h0 == h1)
                for (size_t o = (size_t)w0 * (h0 / 6); o < (size_t)w0 * h0; o += 7) { e += abs((int)R[o] - (int)T[o]); c++; }
            free(R); free(T);
        }
        if (c && e / c < be) { be = e / c; best = off; }
    }
    return best;
}

int main(int argc, char** argv) {
    if (argc < 4) { fprintf(stderr, "usage: taa_compare <ref> <A> <B> [top] [x0,y0,x1,y1] [skip]\n"); return 2; }
    double top = argc > 4 ? atof(argv[4]) : 0.12;
    double rx0 = 0, ry0 = 0, rx1 = 1, ry1 = 1;
    if (argc > 5 && sscanf(argv[5], "%lf,%lf,%lf,%lf", &rx0, &ry0, &rx1, &ry1) != 4) { rx0 = ry0 = 0; rx1 = ry1 = 1; }
    int skip = argc > 6 ? atoi(argv[6]) : 0;

    int n0, n1, n2;
    char **L0 = list(argv[1], &n0), **L1 = list(argv[2], &n1), **L2 = list(argv[3], &n2);
    if (!n0 || !n1 || !n2) { printf("no pictures\n"); return 0; }
    int oa = align(argv[1], L0, n0, argv[2], L1, n1), ob = align(argv[1], L0, n0, argv[3], L2, n2);
    printf("alignment: A %+d, B %+d pictures\n", oa, ob);
    int n = n1 < n2 ? n1 : n2;
    double ea = 0, eb = 0, eea = 0, eeb = 0, cnt = 0, ecnt = 0, wb = 0, wa = 0, gh = 0;
    uint64_t ha[256] = { 0 }, hb[256] = { 0 };
    int pics = 0;
    int16_t *pa_e = NULL, *pb_e = NULL;
    double sha = 0, shb = 0, shea = 0, sheb = 0, shc = 0, shec = 0;
    for (int i = skip; i < n; i++) {
        /* the reference's picture k with A's k - oa and B's k - ob */
        int k = i, ia = k - oa, ib = k - ob;
        if (k >= n0 || ia < 0 || ia >= n1 || ib < 0 || ib >= n2) continue;
        char p0[1200], p1[1200], p2[1200];
        snprintf(p0, sizeof p0, "%s\\%s", argv[1], L0[k]);
        snprintf(p1, sizeof p1, "%s\\%s", argv[2], L1[ia]);
        snprintf(p2, sizeof p2, "%s\\%s", argv[3], L2[ib]);
        int w0, h0, w1, h1, w2, h2;
        uint8_t *R = read_luma(p0, &w0, &h0), *A = read_luma(p1, &w1, &h1), *B = read_luma(p2, &w2, &h2);
        if (R && A && B && w0 == w1 && w0 == w2 && h0 == h1 && h0 == h2) {
            int x0 = (int)(rx0 * w0) + 1, x1 = (int)(rx1 * w0) - 1, y0 = (int)(ry0 * h0) + 1, y1 = (int)(ry1 * h0) - 1;
            int yt = (int)(top * h0);
            if (y0 < yt) y0 = yt;
            int have = pa_e != NULL;
            if (!pa_e) { pa_e = calloc((size_t)w0 * h0, 2); pb_e = calloc((size_t)w0 * h0, 2); }
            for (int y = y0; y < y1; y++)
                for (int x = x0; x < x1; x++) {
                    size_t o = (size_t)y * w0 + x;
                    int r = R[o], da = abs((int)A[o] - r), db = abs((int)B[o] - r);
                    ea += da; eb += db; cnt++;
                    ha[da]++; hb[db]++;
                    int lo = 255, hi = 0;
                    for (int j = -1; j <= 1; j++) for (int k = -1; k <= 1; k++) { int v = R[o + (size_t)j * w0 + k]; if (v < lo) lo = v; if (v > hi) hi = v; }
                    int sa_ = (int)A[o] - r, sb_ = (int)B[o] - r;
                    if (have) {
                        int ta = abs(sa_ - pa_e[o]), tb = abs(sb_ - pb_e[o]);
                        sha += ta; shb += tb; shc++;
                        if (hi - lo > 24) { shea += ta; sheb += tb; shec++; }
                    }
                    pa_e[o] = (int16_t)sa_; pb_e[o] = (int16_t)sb_;
                    if (hi - lo > 24) { eea += da; eeb += db; ecnt++; }
                    if (db > da + 24) wb++;
                    if (da > db + 24) wa++;
                    if (db - da - 8 > 0) gh += db - da - 8;
                }
            pics++;
        }
        free(R); free(A); free(B);
    }
    if (!cnt) { printf("no matching pictures\n"); return 0; }
    uint64_t c99 = (uint64_t)(cnt * 0.99), sa = 0, sb = 0;
    int pa = 255, pb = 255;
    for (int k = 0; k < 256; k++) { sa += ha[k]; if (sa >= c99) { pa = k; break; } }
    for (int k = 0; k < 256; k++) { sb += hb[k]; if (sb >= c99) { pb = k; break; } }
    printf("pictures %d: A err %.3f (edges %.3f) p99 %d | B err %.3f (edges %.3f) p99 %d | B worse %.4f%% A worse %.4f%% | ghost %.4f\n",
           pics, ea / cnt, ecnt ? eea / ecnt : 0.0, pa, eb / cnt, ecnt ? eeb / ecnt : 0.0, pb, 100.0 * wb / cnt, 100.0 * wa / cnt, gh / cnt);
    printf("shimmer: A %.3f (edges %.3f) | B %.3f (edges %.3f) | B / A %.3f (edges %.3f)\n", shc ? sha / shc : 0.0, shec ? shea / shec : 0.0,
           shc ? shb / shc : 0.0, shec ? sheb / shec : 0.0, sha > 0 ? shb / sha : 0.0, shea > 0 ? sheb / shea : 0.0);
    return 0;
}
