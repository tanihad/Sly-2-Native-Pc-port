/* (upscale) Detail (sharpness) of a set of BMP pictures: the mean |Laplacian| of luma (4 x centre - the 4 neighbours) over
 * the picture below the top share (the HUD), and the share of pixels where it exceeds 24 (edges / fine texture). Two sets of
 * the same camera path (the in-run A/B's A and B pictures) compare softness: TAA's blur shows as less detail than MSAA's.
 *   taa_detail <dir with frame_*.bmp> [top share left out, 0.12] */
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <windows.h>

int main(int argc, char** argv) {
    if (argc < 2) { fprintf(stderr, "usage: taa_detail <dir> [top]\n"); return 2; }
    double top = argc > 2 ? atof(argv[2]) : 0.12;
    char pat[1024];
    snprintf(pat, sizeof pat, "%s\\frame_*.bmp", argv[1]);
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) { printf("no pictures\n"); return 0; }
    double sum = 0, cnt = 0, big = 0;
    int pics = 0;
    do {
        char p[1200];
        snprintf(p, sizeof p, "%s\\%s", argv[1], fd.cFileName);
        FILE* f = fopen(p, "rb");
        if (!f) continue;
        uint8_t hd[54];
        if (fread(hd, 1, 54, f) != 54 || hd[28] != 32) { fclose(f); continue; }
        int32_t w, hh; uint32_t off;
        memcpy(&off, hd + 10, 4); memcpy(&w, hd + 18, 4); memcpy(&hh, hd + 22, 4);
        int flip = hh > 0;
        if (hh < 0) hh = -hh;
        uint8_t* raw = malloc((size_t)w * hh * 4);
        uint8_t* L = malloc((size_t)w * hh);
        fseek(f, (long)off, SEEK_SET);
        if (fread(raw, 4, (size_t)w * hh, f) != (size_t)w * hh) { free(raw); free(L); fclose(f); continue; }
        fclose(f);
        for (int y = 0; y < hh; y++) {
            const uint8_t* s = raw + (size_t)(flip ? hh - 1 - y : y) * w * 4;
            for (int x = 0; x < w; x++) L[(size_t)y * w + x] = (uint8_t)((54 * s[4 * x + 2] + 183 * s[4 * x + 1] + 19 * s[4 * x]) >> 8);
        }
        for (int y = (int)(top * hh) + 1; y < hh - 1; y++)
            for (int x = 1; x < w - 1; x++) {
                size_t o = (size_t)y * w + x;
                int v = abs(4 * L[o] - L[o - 1] - L[o + 1] - L[o - w] - L[o + w]);
                sum += v; cnt++;
                if (v > 24) big++;
            }
        free(raw); free(L);
        pics++;
    } while (FindNextFileA(h, &fd));
    FindClose(h);
    printf("pictures %d: detail %.3f (mean |laplacian|), %.3f%% of pixels above 24\n", pics, cnt ? sum / cnt : 0.0, cnt ? 100.0 * big / cnt : 0.0);
    return 0;
}
