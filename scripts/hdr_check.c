/* (hdr) Numbers of HDR presents (notes/hdr.md "Verification"): reads the dumps of PS2_HDR_DUMP (runtime/gpu/gpu_hdr.h) -
 * hdr_<n>.pfm (the presented picture in nits, BT.709), sdr_<n>.ppm (the picture's SDR values), mask_<n>.pgm (the HUD
 * mask of a modern frame: 255 = drawn by the HUD), hdr_<n>.txt (paper white, peak, curve) - and checks, pixel by pixel
 * where the picture is shown 1:1:
 *   black      SDR (0,0,0) -> 0 nits
 *   paper      every pixel the expansion leaves alone (HUD / menus / non-modern pictures, the 3D below the knee) =
 *              paper x the SDR value's light (gamma 2.2), within the encoding's precision
 *   HUD        no HUD pixel above the paper white
 *   highlights the 3D's pixels = the model's expansion of their SDR value, never darker than SDR, at most the peak
 * Build: clang -O2 -o build\hdr_check.exe scripts\hdr_check.c     Run: build\hdr_check.exe <dump dir> [n]
 * Exit 0: every checked dump passes. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static unsigned char* read_pnm(const char* path, int want, int* w, int* h) {
    FILE* f = fopen(path, "rb");
    if (!f) return NULL;
    int t, mx;
    if (fscanf(f, "P%d %d %d %d", &t, w, h, &mx) != 4 || t != want || mx != 255) { fclose(f); return NULL; }
    fgetc(f);
    int c = want == 6 ? 3 : 1;
    unsigned char* p = malloc((size_t)*w * *h * c);
    if (p && fread(p, (size_t)c, (size_t)*w * *h, f) != (size_t)*w * *h) { free(p); p = NULL; }
    fclose(f);
    return p;
}
static float* read_pfm(const char* path, int* w, int* h) {
    FILE* f = fopen(path, "rb");
    if (!f) return NULL;
    char t[3] = { 0 };
    float sc;
    if (fscanf(f, "%2s %d %d %f", t, w, h, &sc) != 4 || strcmp(t, "PF")) { fclose(f); return NULL; }
    fgetc(f);
    float* p = malloc((size_t)*w * *h * 12);
    if (p && fread(p, 12, (size_t)*w * *h, f) != (size_t)*w * *h) { free(p); p = NULL; }
    fclose(f);
    return p;
}

static int srgb;
static float lin(float g) {
    if (srgb) return g <= 0.04045f ? g / 12.92f : powf((g + 0.055f) / 1.055f, 2.4f);
    return powf(g, 2.2f);
}

static int check(const char* dir, int n) {
    char p[600];
    snprintf(p, sizeof p, "%s/hdr_%04d.txt", dir, n);
    FILE* f = fopen(p, "r");
    if (!f) return -1;
    unsigned vb;
    char fmt[16], eotf[16];
    float paper, peak, knee, pw, satw;
    int scene, hasmask, pwid, phei;
    int k = fscanf(f, "vblank %u format %15s paper %f peak %f knee %f pow %f satw %f eotf %15s scene %d mask %d picture %dx%d", &vb, fmt,
                   &paper, &peak, &knee, &pw, &satw, eotf, &scene, &hasmask, &pwid, &phei);
    fclose(f);
    if (k != 12) { printf("%s: bad header\n", p); return 1; }
    srgb = !strcmp(eotf, "srgb");
    int w, h, sw = 0, sh = 0, mw = 0, mh = 0;
    snprintf(p, sizeof p, "%s/hdr_%04d.pfm", dir, n);
    float* hd = read_pfm(p, &w, &h);
    snprintf(p, sizeof p, "%s/sdr_%04d.ppm", dir, n);
    unsigned char* sd = read_pnm(p, 6, &sw, &sh);
    snprintf(p, sizeof p, "%s/mask_%04d.pgm", dir, n);
    unsigned char* mk = read_pnm(p, 5, &mw, &mh);
    if (!hd) { printf("dump %d: no HDR picture\n", n); return 1; }
    /* global numbers */
    double mx = 0;
    long cnt[64] = { 0 };
    for (long i = 0; i < (long)w * h; i++) {
        float* c = hd + i * 3;
        float y = 0.2126f * c[0] + 0.7152f * c[1] + 0.0722f * c[2];
        if (y > mx) mx = y;
        int b = y <= 0 ? 0 : (int)(log2f(y + 1.0f) * 4.0f);
        cnt[b > 63 ? 63 : b]++;
    }
    long tot = (long)w * h, acc = 0;
    double p999 = 0;
    for (int b = 0; b < 64; b++) { acc += cnt[b]; if (acc >= tot - tot / 1000) { p999 = exp2(b / 4.0) - 1.0; break; } }
    printf("dump %d (v%u, %s, paper %.0f, peak %.0f, picture %dx%d%s): output %dx%d, max luminance %.1f nits, 99.9th percentile < %.0f nits\n",
           n, vb, fmt, paper, peak, pwid, phei, hasmask ? ", HUD mask" : ", no mask (all at the paper white)", w, h, mx, p999);
    int fail = 0;
    if (mx > peak * 1.03 + 1.0) { printf("  FAIL: above the peak (%.1f > %.0f)\n", mx, peak); fail = 1; }
    double tol = !strcmp(fmt, "scrgb") ? 0.004 : 0.025;   /* (relative: half floats / 10-bit PQ steps through BT.2020) */
    int ow = 0, oh = 0;
    snprintf(p, sizeof p, "%s/out_%04d.ppm", dir, n);
    unsigned char* od = read_pnm(p, 6, &ow, &oh);
    if (od && (ow != w || oh != h)) { free(od); od = NULL; }
    if (od) {   /* the whole output against the same present in SDR (out_<n>.ppm, 8-bit, the overlay included): every pixel
                 * the SDR value (per channel within 2 SDR codes - the 8-bit reference's rounding, HDR10's 10-bit PQ steps - or
                 * 0.15 nits - the BT.2020 round trip of tiny channels of saturated colours), or brighter (an expanded
                 * highlight; none without a HUD mask), never darker (luminance) */
        long flat = 0, brighter = 0, dark = 0, off = 0, pw255 = 0;
        double worst = 0, pwsum = 0;
        for (long i = 0; i < tot; i++) {
            const unsigned char* s = od + i * 3;
            const float* c = hd + ((long)(h - 1 - i / w) * w + i % w) * 3;
            double d[3], dworst = 0, ye = 0, ya = 0.2126 * c[0] + 0.7152 * c[1] + 0.0722 * c[2];
            static const double kl[3] = { 0.2126, 0.7152, 0.0722 };
            /* (a small channel of a saturated colour is off by a share of the pixel's BRIGHTEST channel after the BT.709 ->
             * BT.2020 -> BT.709 round trip: tolerated within tol of that channel, as the picture-level check below does -
             * the ep3 hub's teal: red 0.24 vs 0.43 nits next to 52-nit blue) */
            int smax = s[0] > s[1] ? s[0] : s[1];
            double emax = paper * lin((smax > s[2] ? smax : s[2]) / 255.0f);
            for (int q = 0; q < 3; q++) {   /* the HDR value as an SDR code value */
                double v = c[q] / paper, e = paper * lin(s[q] / 255.0f);
                double g = v <= 0 ? 0 : srgb ? (v <= 0.0031308 ? v * 12.92 : 1.055 * pow(v, 1 / 2.4) - 0.055) : pow(v, 1 / 2.2);
                d[q] = g * 255.0 - s[q];
                ye += kl[q] * e;
                if (fabs(d[q]) > 2.0 && fabs(c[q] - e) > 0.15 && fabs(c[q] - e) > tol * (emax + 0.1) && fabs(d[q]) > dworst)
                    dworst = fabs(d[q]);
            }
            if (ya < ye * 0.98 - 0.1) {
                if (getenv("HDR_CHECK_VERBOSE") && dark < 12)
                    printf("    darker px %ld,%ld sdr %d,%d,%d: hdr codes %.1f %.1f %.1f\n", i % w, i / w, s[0], s[1], s[2], s[0] + d[0], s[1] + d[1], s[2] + d[2]);
                dark++;
            } else if (ya > ye * 1.02 + 0.1) brighter++;
            else {
                flat++;
                if (dworst > 0) off++;
                double wc = fmax(fabs(d[0]), fmax(fabs(d[1]), fabs(d[2])));
                if (wc > worst && dworst > 0) worst = wc;
                if (dworst > 0 && getenv("HDR_CHECK_VERBOSE") && off < 12)
                    printf("    off px %ld,%ld sdr %d,%d,%d: hdr codes %.1f %.1f %.1f\n", i % w, i / w, s[0], s[1], s[2], s[0] + d[0], s[1] + d[1], s[2] + d[2]);
            }
            if (s[0] == 255 && s[1] == 255 && s[2] == 255 && ya <= ye * 1.02 + 0.1) { pw255++; pwsum += ya; }
        }
        printf("  output vs the SDR present: %ld pixels equal, %ld of them off (worst %.1f codes); SDR white -> %.1f nits over %ld pixels; %ld "
               "brighter (%.2f%%), %ld darker\n", flat, off, worst, pw255 ? pwsum / pw255 : 0.0, pw255, brighter, 100.0 * brighter / tot, dark);
        if (dark || off > tot / 10000) { printf("  FAIL: the output departs from the SDR present\n"); fail = 1; }
        if (!hasmask && brighter) { printf("  FAIL: expanded pixels in a picture without a HUD mask\n"); fail = 1; }
    }
    if (!sd || sw != w || sh != h) {
        printf("  (picture %dx%d is resampled to the output: the picture-level checks skipped)\n", sw, sh);
        free(hd); free(sd); free(mk); free(od);
        return fail;
    }
    if (mk && (mw != w || mh != h)) { free(mk); mk = NULL; }
    /* per pixel: the expected nits from the SDR value (shaders/present.hlsl h_expand / h_encode); pixels the SDR present
     * shows differently from the picture (the Options menu / frame counter over it, a movie) are left out */
    long nblack = 0, npaperw = 0, nhud = 0, nscene = 0, nexp = 0, bad_flat = 0, bad_exp = 0, darker = 0, hud_over = 0, nover = 0;
    double blackmax = 0, paperw_sum = 0, hudmax = 0, gainmax = 1, worst_flat = 0, worst_exp = 0;
    float gmax = scene ? peak / paper - 1.0f : 0.0f;
    int verbose_n = 0;
    for (long i = 0; i < tot; i++) {
        const unsigned char* s = sd + i * 3;
        if (od && (od[i * 3] != s[0] || od[i * 3 + 1] != s[1] || od[i * 3 + 2] != s[2])) { nover++; continue; }
        const float* c = hd + ((long)(h - 1 - i / w) * w + i % w) * 3;   /* (PFM rows are bottom-up) */
        int hud = !mk || mk[i] > 127;
        float l[3], m, y, t, gain = 1.0f;
        for (int q = 0; q < 3; q++) l[q] = lin(s[q] / 255.0f);
        y = 0.2126f * l[0] + 0.7152f * l[1] + 0.0722f * l[2];
        m = y + (fmaxf(l[0], fmaxf(l[1], l[2])) - y) * satw;
        t = (m - knee) / (1.0f - knee);
        t = t < 0 ? 0 : t > 1 ? 1 : t;
        if (!hud) gain = 1.0f + gmax * powf(t, pw);
        if (gain <= 1.0001f) gain = 1.0f;
        /* error: the largest channel difference relative to the pixel's brightest expected channel (+ 0.1 nit: the darkest
         * code steps; HDR10's 10-bit PQ and its BT.2020 round trip move small channels of saturated colours most) */
        double err = 0, emax = 0;
        for (int q = 0; q < 3; q++) if (paper * l[q] * gain > emax) emax = paper * l[q] * gain;
        for (int q = 0; q < 3; q++) {
            double d = fabs(c[q] - paper * l[q] * gain) / (emax + 0.1);
            if (d > err) err = d;
        }
        if (!hud && 0.2126 * c[0] + 0.7152 * c[1] + 0.0722 * c[2] < paper * y * (1.0 - tol) - 0.05) darker++;
        if (!s[0] && !s[1] && !s[2]) { nblack++; for (int q = 0; q < 3; q++) if (c[q] > blackmax) blackmax = c[q]; }
        if (hud) {
            nhud++;
            for (int q = 0; q < 3; q++) if (c[q] > hudmax) hudmax = c[q];
            if (c[0] > paper * (1 + tol) + 0.05 || c[1] > paper * (1 + tol) + 0.05 || c[2] > paper * (1 + tol) + 0.05) hud_over++;
            if (s[0] == 255 && s[1] == 255 && s[2] == 255) { npaperw++; paperw_sum += 0.2126 * c[0] + 0.7152 * c[1] + 0.0722 * c[2]; }
        } else nscene++;
        if (getenv("HDR_CHECK_VERBOSE") && err > tol * (gain > 1.0f ? 2 : 1) && verbose_n < 25) {
            verbose_n++;
            printf("    px %ld,%ld sdr %d,%d,%d mask %d gain %.3f: nits %.2f %.2f %.2f expected %.2f %.2f %.2f\n", i % w, i / w, s[0], s[1], s[2],
                   mk ? mk[i] : -1, gain, c[0], c[1], c[2], paper * l[0] * gain, paper * l[1] * gain, paper * l[2] * gain);
        }
        if (gain > 1.0f) {
            nexp++;
            if (gain > gainmax) gainmax = gain;
            if (err > tol * 2) bad_exp++;
            if (err > worst_exp) worst_exp = err;
        } else {
            if (err > tol) bad_flat++;
            if (err > worst_flat) worst_flat = err;
        }
    }
    printf("  black: %ld pixels, max %.3f nits | paper white: %ld HUD pixels at SDR white, mean %.1f nits | HUD: %ld pixels, max %.1f nits, "
           "%ld above the paper white | %ld pixels under the overlay / a movie left out\n", nblack, blackmax, npaperw,
           npaperw ? paperw_sum / npaperw : 0.0, nhud, hudmax, hud_over, nover);
    printf("  3D: %ld pixels, %ld expanded (%.2f%%), largest gain %.2f | unexpanded pixels off paper x SDR: %ld (worst %.2f%%) | expanded off the "
           "model: %ld (worst %.2f%%) | darker than SDR: %ld\n", nscene, nexp, 100.0 * nexp / tot, gainmax, bad_flat, worst_flat * 100, bad_exp,
           worst_exp * 100, darker);
    if (blackmax > 0.05) { printf("  FAIL: black is not black\n"); fail = 1; }
    if (hud_over) { printf("  FAIL: HUD pixels above the paper white\n"); fail = 1; }
    if (bad_flat > tot / 10000 || bad_exp > tot / 10000) { printf("  FAIL: pixels off the model\n"); fail = 1; }
    if (darker) { printf("  FAIL: 3D pixels darker than SDR\n"); fail = 1; }
    free(hd); free(sd); free(mk); free(od);
    return fail;
}

int main(int argc, char** argv) {
    if (argc < 2) { fprintf(stderr, "usage: hdr_check <dump dir> [n]\n"); return 2; }
    int fail = 0, any = 0;
    for (int n = argc > 2 ? atoi(argv[2]) : 0; n < 10000; n++) {
        int r = check(argv[1], n);
        if (r < 0) break;
        any = 1;
        fail |= r;
        if (argc > 2) break;
    }
    if (!any) { printf("no dumps in %s\n", argv[1]); return 2; }
    printf("%s\n", fail ? "hdr_check: FAIL" : "hdr_check: PASS");
    return fail;
}
