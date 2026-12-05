/* (charshadow) The characters' brightness in a run of BMP dumps (PS2_DUMP_BMP=1, 32-bit BGRX): per picture, the mean
 * luma (BT.709 weights on the display values, 0..255) and RGB of the counted pixels in a region.
 *   charlum <dir with frame_*.bmp> [region "x0,y0,x1,y1" (shares; default all)] [ref dir | -] [dark (default 24)]
 * Counted pixels: without a ref dir, every pixel that is not the pure-magenta marker of PS2_REIM_DBG=11 (the picture on
 * the game-lit - the characters - only); with a ref dir, the pixels whose luma in the ref's picture of the same name is
 * below dark (a silhouette the game draws dark, e.g. Sly hiding on the museum's rope, from a Faithful run).
 * Prints one line per picture: "frame_<n> <count> <luma> <r> <g> <b>" (count 0: "-"). Exit 0. */
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <windows.h>

static uint8_t* read_bmp(const char* path, int* ow, int* oh) {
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
    uint8_t* p = malloc((size_t)w * h * 4);
    for (int y = 0; y < h; y++) {
        uint8_t* row = p + (size_t)(flip ? h - 1 - y : y) * w * 4;
        if (fread(row, 4, (size_t)w, f) != (size_t)w) { free(p); fclose(f); return NULL; }
    }
    fclose(f);
    *ow = w; *oh = h;
    return p;
}

typedef struct { int n; char name[64]; } ent;
static int cmp(const void* a, const void* b) { return ((const ent*)a)->n - ((const ent*)b)->n; }

int main(int argc, char** argv) {
    if (argc < 2) { fprintf(stderr, "usage: charlum dir [x0,y0,x1,y1] [refdir|-] [dark]\n"); return 1; }
    float r0[4] = { 0, 0, 1, 1 };
    if (argc > 2 && strcmp(argv[2], "-")) sscanf(argv[2], "%f,%f,%f,%f", &r0[0], &r0[1], &r0[2], &r0[3]);
    const char* ref = argc > 3 && strcmp(argv[3], "-") ? argv[3] : NULL;
    int dark = argc > 4 ? atoi(argv[4]) : 24;
    char pat[1024];
    snprintf(pat, sizeof pat, "%s\\frame_*.bmp", argv[1]);
    WIN32_FIND_DATAA fd;
    HANDLE hf = FindFirstFileA(pat, &fd);
    if (hf == INVALID_HANDLE_VALUE) { fprintf(stderr, "no pictures in %s\n", argv[1]); return 1; }
    ent* E = NULL; int ne = 0, ce = 0;
    do {
        if (ne == ce) { ce = ce ? ce * 2 : 256; E = realloc(E, sizeof(ent) * ce); }
        E[ne].n = atoi(fd.cFileName + 6);
        snprintf(E[ne].name, sizeof E[ne].name, "%s", fd.cFileName);
        ne++;
    } while (FindNextFileA(hf, &fd));
    FindClose(hf);
    qsort(E, ne, sizeof(ent), cmp);
    for (int i = 0; i < ne; i++) {
        char path[1200];
        snprintf(path, sizeof path, "%s\\%s", argv[1], E[i].name);
        int w, h, rw = 0, rh = 0;
        uint8_t* p = read_bmp(path, &w, &h);
        if (!p) continue;
        uint8_t* q = NULL;
        if (ref) {
            snprintf(path, sizeof path, "%s\\%s", ref, E[i].name);
            q = read_bmp(path, &rw, &rh);
            if (!q || rw != w || rh != h) { free(p); free(q); continue; }
        }
        int x0 = (int)(r0[0] * w), y0 = (int)(r0[1] * h), x1 = (int)(r0[2] * w), y1 = (int)(r0[3] * h);
        double s = 0, sr = 0, sg = 0, sb = 0; long n = 0;
        for (int y = y0; y < y1; y++)
            for (int x = x0; x < x1; x++) {
                const uint8_t* c = p + ((size_t)y * w + x) * 4;   /* B G R X */
                if (q) {
                    const uint8_t* d = q + ((size_t)y * w + x) * 4;
                    if (0.0722 * d[0] + 0.7152 * d[1] + 0.2126 * d[2] >= dark) continue;
                } else if (c[2] >= 250 && c[1] <= 5 && c[0] >= 250) continue;
                s += 0.0722 * c[0] + 0.7152 * c[1] + 0.2126 * c[2];
                sr += c[2]; sg += c[1]; sb += c[0];
                n++;
            }
        if (n) printf("frame_%d %ld %.3f %.3f %.3f %.3f\n", E[i].n, n, s / n, sr / n, sg / n, sb / n);
        else printf("frame_%d 0 - - - -\n", E[i].n);
        free(p); free(q);
    }
    return 0;
}
