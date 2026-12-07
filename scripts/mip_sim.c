/* (mips) Offline shimmer simulator for the enhanced textures' distant-surface sampling (notes/enhanced-textures.md
 * "Distant surfaces"). A textured ground plane seen from a slowly moving camera, rendered from one texture with the
 * game's mip filters and an approximation of D3D11's trilinear + anisotropic filtering (the footprint's major axis split
 * into N = min(ceil(major / minor), max) trilinear taps at LOD log2(major / N) + bias), against a reference (16 x 16 box-
 * supersampled level 0 per pixel: the ideal anti-aliased picture). Per configuration and distance band (rows: far = the
 * upper half of the ground, near = the lower half):
 *   flicker  mean temporal second difference of the error to the reference, |D(t) - (D(t-1) + D(t+1)) / 2|, D = I - R:
 *            the change between pictures that the ideal picture does not have (shimmer, crawl)
 *   shimmer  mean |I(t) - (I(t-1) + I(t+1)) / 2| (the picture's own temporal second difference; motion included)
 *   error    RMS difference to the reference (blur and aliasing both raise it)
 *   detail   mean |Laplacian| relative to the reference's (1.0 = as sharp as ideal; above: aliasing, below: blur)
 *   mip_sim <texture.bmp (32-bit, square power of two)> [frames 48] [width 320]
 * Prints one line per configuration (old = 0.1.1359: cubic mips, bias -0.75; new = windowed sinc, bias 0). */
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <math.h>

typedef struct { int s; float* p; } level;   /* RGB float, s x s */
static level L0[2][16];
static int NL;

static float* read_bmp(const char* path, int* ow) {
    FILE* f = fopen(path, "rb");
    if (!f) return NULL;
    uint8_t hd[54];
    if (fread(hd, 1, 54, f) != 54 || hd[0] != 'B' || hd[1] != 'M' || (hd[28] != 32 && hd[28] != 24)) { fclose(f); return NULL; }
    int32_t w, h; uint32_t off; int bpp = hd[28] / 8;
    memcpy(&off, hd + 10, 4); memcpy(&w, hd + 18, 4); memcpy(&h, hd + 22, 4);
    if (h < 0) h = -h;
    if (w != h || (w & (w - 1)) || w < 8) { fclose(f); return NULL; }
    fseek(f, (long)off, SEEK_SET);
    float* p = malloc((size_t)w * h * 3 * sizeof(float));
    int stride = (w * bpp + 3) & ~3;
    uint8_t* row = malloc(stride);
    for (int y = 0; y < h; y++) {
        if (fread(row, 1, stride, f) != (size_t)stride) break;
        for (int x = 0; x < w; x++) for (int c = 0; c < 3; c++) p[((size_t)y * w + x) * 3 + c] = row[x * bpp + 2 - c];
    }
    free(row); fclose(f);
    *ow = w;
    return p;
}

/* mip level from the previous one: 0 the cubic half-way (4 taps), 1 the 6-tap windowed sinc; RGB clamped to the 2x2 range */
static void build(int m, float* src, int s) {
    static const float cw[4] = { -0.0625f, 0.5625f, 0.5625f, -0.0625f };
    static const float sw[6] = { -0.0646646f, 0.1314938f, 0.4331708f, 0.4331708f, 0.1314938f, -0.0646646f };
    NL = 0;
    L0[m][NL].s = s; L0[m][NL].p = src; NL++;
    while (s > 1) {
        int ds = s / 2;
        float* d = malloc((size_t)ds * ds * 3 * sizeof(float));
        float* p = L0[m][NL - 1].p;
        int n = m ? 6 : 4, o = m ? 2 : 1;
        const float* w = m ? sw : cw;
        for (int y = 0; y < ds; y++) for (int x = 0; x < ds; x++) for (int c = 0; c < 3; c++) {
            float acc = 0, lo = 1e9f, hi = -1e9f;
            for (int j = 0; j < n; j++) for (int i = 0; i < n; i++) {
                int sx = (x * 2 - o + i) & (s - 1), sy = (y * 2 - o + j) & (s - 1);
                float t = p[((size_t)sy * s + sx) * 3 + c];
                acc += t * w[i] * w[j];
                if (i >= o && i <= o + 1 && j >= o && j <= o + 1) { if (t < lo) lo = t; if (t > hi) hi = t; }
            }
            d[((size_t)y * ds + x) * 3 + c] = acc < lo ? lo : acc > hi ? hi : acc;
        }
        L0[m][NL].s = ds; L0[m][NL].p = d; NL++;
        s = ds;
    }
}

static void bilin(const level* l, float u, float v, float* o) {   /* u, v normalized, wrap */
    int s = l->s;
    float x = u * s - 0.5f, y = v * s - 0.5f;
    int x0 = (int)floorf(x), y0 = (int)floorf(y);
    float fx = x - x0, fy = y - y0;
    for (int c = 0; c < 3; c++) {
        float a = l->p[((size_t)(y0 & (s - 1)) * s + (x0 & (s - 1))) * 3 + c], b = l->p[((size_t)(y0 & (s - 1)) * s + ((x0 + 1) & (s - 1))) * 3 + c];
        float d = l->p[((size_t)((y0 + 1) & (s - 1)) * s + (x0 & (s - 1))) * 3 + c], e = l->p[((size_t)((y0 + 1) & (s - 1)) * s + ((x0 + 1) & (s - 1))) * 3 + c];
        o[c] = (a + (b - a) * fx) * (1 - fy) + (d + (e - d) * fx) * fy;
    }
}
static void trilin(int m, float u, float v, float lod, float* o) {
    if (lod < 0) lod = 0;
    if (lod > NL - 1) lod = (float)(NL - 1);
    int l = (int)floorf(lod);
    float f = lod - l, a[3], b[3];
    bilin(&L0[m][l], u, v, a);
    if (f > 0 && l + 1 < NL) { bilin(&L0[m][l + 1], u, v, b); for (int c = 0; c < 3; c++) a[c] += (b[c] - a[c]) * f; }
    for (int c = 0; c < 3; c++) o[c] = a[c];
}
/* D3D11-like anisotropic: gradients in normalized uv (scaled by 2^bias like the game's e_ps.x) */
static void aniso(int m, int maxa, float u, float v, float dux, float dvx, float duy, float dvy, float* o) {
    int s = L0[m][0].s;
    float px = sqrtf(dux * dux + dvx * dvx) * s, py = sqrtf(duy * duy + dvy * dvy) * s;
    float pmax = px > py ? px : py, pmin = px > py ? py : px;
    if (pmin < 1e-6f) pmin = 1e-6f;
    int n = (int)ceilf(pmax / pmin);
    if (n > maxa) n = maxa;
    if (n < 1) n = 1;
    float lod = log2f(pmax / n);
    float au = px > py ? dux : duy, av = px > py ? dvx : dvy;
    float acc[3] = { 0, 0, 0 }, t[3];
    for (int i = 0; i < n; i++) {
        float k = (i + 0.5f) / n - 0.5f;
        trilin(m, u + au * k, v + av * k, lod, t);
        for (int c = 0; c < 3; c++) acc[c] += t[c];
    }
    for (int c = 0; c < 3; c++) o[c] = acc[c] / n;
}

/* the camera: height 1, pitch down 12 degrees, moving forward 0.004 tiles and sideways 0.0015 per frame; a tile = the
 * texture once; 60 degrees of vertical field of view */
static int W, H;
static void ray(float sx, float sy, int t, float* u, float* v, int* hit) {
    float fov = 60.0f * 3.14159265f / 180.0f, fy = 1.0f / tanf(fov / 2);
    float nx = (2 * sx / W - 1) * W / (float)H, ny = 1 - 2 * sy / H;
    float pitch = 12.0f * 3.14159265f / 180.0f;
    float dy = ny * cosf(pitch) - fy * sinf(pitch), dz = ny * sinf(pitch) + fy * cosf(pitch);
    if (dy >= -1e-4f) { *hit = 0; return; }
    float k = -1.0f / dy;
    float wx = nx * k, wz = dz * k;
    if (wz > 60.0f) { *hit = 0; return; }
    *hit = 1;
    *u = (wx + 0.0015f * t) * 0.5f;   /* (two world units per tile) */
    *v = (wz + 0.004f * t * 4) * 0.5f;
}

typedef struct { const char* name; int mode; float bias; int maxa; } cfg;

int main(int argc, char** argv) {
    if (argc < 2) { fprintf(stderr, "usage: mip_sim <texture.bmp> [frames] [width]\n"); return 2; }
    int s;
    float* t0 = read_bmp(argv[1], &s);
    if (!t0) { printf("cannot read %s (32/24-bit square power-of-two BMP)\n", argv[1]); return 1; }
    int F = argc > 2 ? atoi(argv[2]) : 48;
    W = argc > 3 ? atoi(argv[3]) : 320;
    H = W * 9 / 16;
    float* t1 = malloc((size_t)s * s * 3 * sizeof(float));
    memcpy(t1, t0, (size_t)s * s * 3 * sizeof(float));
    build(0, t0, s);
    build(1, t1, s);
    static const cfg C[] = {
        { "reference", -1, 0, 0 },
        { "old cubic -0.75 16x", 0, -0.75f, 16 }, { "cubic 0 16x", 0, 0.0f, 16 }, { "sinc -0.5 16x", 1, -0.5f, 16 },
        { "sinc -0.25 16x", 1, -0.25f, 16 }, { "cubic -0.25 16x", 0, -0.25f, 16 }, { "sinc -0.25 8x", 1, -0.25f, 8 }, { "new sinc 0 16x", 1, 0.0f, 16 }, { "sinc 0 8x", 1, 0.0f, 8 },
        { "sinc 0 1x", 1, 0.0f, 1 },
    };
    int NC = (int)(sizeof C / sizeof C[0]);
    size_t np = (size_t)W * H;
    float** img = malloc(sizeof(float*) * NC * F);   /* luma pictures */
    uint8_t* mask = calloc(np, 1);
    int hz = H;                                      /* first ground row */
    for (int c = 0; c < NC; c++)
        for (int t = 0; t < F; t++) {
            float* I = calloc(np, sizeof(float));
            img[c * F + t] = I;
            for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) {
                float u, v, o[3]; int hit;
                if (C[c].mode < 0) {         /* 16 x 16 box supersampling of level 0 */
                    float acc = 0; int nh = 0;
                    for (int j = 0; j < 16; j++) for (int i = 0; i < 16; i++) {
                        ray(x + (i + 0.5f) / 16, y + (j + 0.5f) / 16, t, &u, &v, &hit);
                        if (!hit) continue;
                        bilin(&L0[0][0], u, v, o);
                        acc += 0.2126f * o[0] + 0.7152f * o[1] + 0.0722f * o[2]; nh++;
                    }
                    if (nh == 256) { I[(size_t)y * W + x] = acc / 256; if (t == 0) { mask[(size_t)y * W + x] = 1; if (y < hz) hz = y; } }
                    continue;
                }
                if (!mask[(size_t)y * W + x]) continue;
                float u1, v1, u2, v2; int h1, h2;
                ray(x + 0.5f, y + 0.5f, t, &u, &v, &hit);
                ray(x + 1.5f, y + 0.5f, t, &u1, &v1, &h1);
                ray(x + 0.5f, y + 1.5f, t, &u2, &v2, &h2);
                float g = exp2f(C[c].bias);
                aniso(C[c].mode, C[c].maxa, u, v, (u1 - u) * g, (v1 - v) * g, (u2 - u) * g, (v2 - v) * g, o);
                I[(size_t)y * W + x] = 0.2126f * o[0] + 0.7152f * o[1] + 0.0722f * o[2];
            }
        }
    int mid = hz + (H - hz) / 2;
    double refdet[2] = { 0, 0 };
    for (int c = 0; c < NC; c++) {
        double sh[2] = { 0, 0 }, tf[2] = { 0, 0 }, er[2] = { 0, 0 }, de[2] = { 0, 0 }, n2[2] = { 0, 0 }, n1[2] = { 0, 0 }, nd[2] = { 0, 0 };
        for (int t = 0; t < F; t++) {
            float* I = img[c * F + t];
            float* R = img[t];
            for (int y = 1; y < H - 1; y++) for (int x = 1; x < W - 1; x++) {
                size_t k = (size_t)y * W + x;
                if (!mask[k] || !mask[k - W]) continue;
                int b = y < mid ? 0 : 1;
                if (t > 0 && t < F - 1) {
                    float* Ip = img[c * F + t - 1]; float* In = img[c * F + t + 1]; float* Rp = img[t - 1]; float* Rn = img[t + 1];
                    sh[b] += fabsf(I[k] - 0.5f * (Ip[k] + In[k]));
                    tf[b] += fabsf((I[k] - R[k]) - 0.5f * ((Ip[k] - Rp[k]) + (In[k] - Rn[k])));
                    n2[b]++;
                }
                er[b] += (I[k] - R[k]) * (I[k] - R[k]); n1[b]++;
                de[b] += fabsf(4 * I[k] - I[k - 1] - I[k + 1] - I[k - W] - I[k + W]); nd[b]++;
            }
        }
        if (c == 0) { refdet[0] = de[0] / nd[0]; refdet[1] = de[1] / nd[1]; }
        printf("%-22s far: flicker %6.3f shimmer %6.3f error %6.3f detail %5.3f | near: flicker %6.3f shimmer %6.3f error %6.3f detail %5.3f\n", C[c].name,
               tf[0] / n2[0], sh[0] / n2[0], sqrt(er[0] / n1[0]), de[0] / nd[0] / refdet[0], tf[1] / n2[1], sh[1] / n2[1], sqrt(er[1] / n1[1]), de[1] / nd[1] / refdet[1]);
    }
    return 0;
}
