/* (upscale) Edge quality and ghosting of anti-aliasing modes against a supersampled reference (notes/taa.md "Measuring").
 * Three runs of the same deterministic path (PS2_FRAME_DT_FIXED, anchored pad script) dumped as BMPs (PS2_DUMP_BMP=1):
 * the reference (e.g. render scale 200 % + MSAA 4x, no TAA), mode A (e.g. MSAA 2x) and mode B (e.g. TAA + MSAA 2x).
 * Pictures with the same name are compared pixel by pixel on luma (0..255):
 *   err       mean |X - ref| over all pixels (the region), and over the reference's edge pixels (3 x 3 luma range > 24)
 *   p99       the 99th percentile of |X - ref|
 *   worse     the share of pixels where B is worse than A by more than 24 (smear / ghost trails B adds), and A than B
 *   ghost     mean of max(0, |B - ref| - |A - ref| - 8) (what B adds beyond A's error; trails behind moving characters)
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

int main(int argc, char** argv) {
    if (argc < 4) { fprintf(stderr, "usage: taa_compare <ref> <A> <B> [top] [x0,y0,x1,y1] [skip]\n"); return 2; }
    double top = argc > 4 ? atof(argv[4]) : 0.12;
    double rx0 = 0, ry0 = 0, rx1 = 1, ry1 = 1;
    if (argc > 5 && sscanf(argv[5], "%lf,%lf,%lf,%lf", &rx0, &ry0, &rx1, &ry1) != 4) { rx0 = ry0 = 0; rx1 = ry1 = 1; }
    int skip = argc > 6 ? atoi(argv[6]) : 0;
    char pat[1024];
    snprintf(pat, sizeof pat, "%s\\frame_*.bmp", argv[1]);
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) { printf("no reference pictures\n"); return 0; }
    char** names = NULL; int n = 0, cap = 0;
    do {
        if (n == cap) { cap = cap ? cap * 2 : 256; names = realloc(names, cap * sizeof *names); }
        names[n++] = _strdup(fd.cFileName);
    } while (FindNextFileA(h, &fd));
    FindClose(h);
    qsort(names, n, sizeof *names, cmp);
    double ea = 0, eb = 0, eea = 0, eeb = 0, cnt = 0, ecnt = 0, wb = 0, wa = 0, gh = 0;
    uint64_t ha[256] = { 0 }, hb[256] = { 0 };
    int pics = 0;
    for (int i = skip; i < n; i++) {
        char p0[1200], p1[1200], p2[1200];
        snprintf(p0, sizeof p0, "%s\\%s", argv[1], names[i]);
        snprintf(p1, sizeof p1, "%s\\%s", argv[2], names[i]);
        snprintf(p2, sizeof p2, "%s\\%s", argv[3], names[i]);
        int w0, h0, w1, h1, w2, h2;
        uint8_t *R = read_luma(p0, &w0, &h0), *A = read_luma(p1, &w1, &h1), *B = read_luma(p2, &w2, &h2);
        if (R && A && B && w0 == w1 && w0 == w2 && h0 == h1 && h0 == h2) {
            int x0 = (int)(rx0 * w0) + 1, x1 = (int)(rx1 * w0) - 1, y0 = (int)(ry0 * h0) + 1, y1 = (int)(ry1 * h0) - 1;
            int yt = (int)(top * h0);
            if (y0 < yt) y0 = yt;
            for (int y = y0; y < y1; y++)
                for (int x = x0; x < x1; x++) {
                    size_t o = (size_t)y * w0 + x;
                    int r = R[o], da = abs((int)A[o] - r), db = abs((int)B[o] - r);
                    ea += da; eb += db; cnt++;
                    ha[da]++; hb[db]++;
                    int lo = 255, hi = 0;
                    for (int j = -1; j <= 1; j++) for (int k = -1; k <= 1; k++) { int v = R[o + (size_t)j * w0 + k]; if (v < lo) lo = v; if (v > hi) hi = v; }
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
    return 0;
}
