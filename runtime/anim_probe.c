/* (animsmooth) Motion probe: does every moving thing advance smoothly, every game frame, above 60 fps? (notes/frame-rate.md
 * "Smooth motion above 60 fps"). Measurement only; nothing changes unless PS2_ANIM_PROBE is set.
 *
 *   PS2_ANIM_PROBE=<from_s>[:<to_s>]   measure between these wall seconds after the process start
 *   PS2_ANIM_PROBE_CSV=<file>          also one line per game frame: frame, wall ms, game t, dt, items, changed, camera,
 *                                      Sly-ish (largest bone palette) root speed and pose speed
 *
 * Called on the EE thread when the game has written a frame's DMA chain (patch r2_frame -> r2_trace_frame, 0x158400), so
 * the game clock (0x2DDED0: +0 t, +4 dt) is the frame's own. The chain is walked like interp.c does. Every UNPACK of
 * per-frame data (the frame's DMA arena below 0x500000) is an "item", keyed by the static mesh the object CALLs next
 * (+ occurrence) - or, for groups that end in an MSCAL without one (particles, EE-built geometry), by their REF source /
 * ordinal - and its VU1 destination.
 *  - Repeats: its data is hashed and compared with the previous frame's. A thing that moves changes every frame; a
 *    stepping one (quantised to a slower tick) repeats its exact data for 1..4 frames between changes ("steps").
 *  - Evenness (camera VU 6, world matrices VU 0, bone palettes VU 0x21+): the distance d moved since the previous frame
 *    (bones: the bones' positions in the first bone's frame, i.e. the pose without the root motion) and the rate d / dt.
 *    Moving at a steady speed, consecutive rates agree; a thing that advances per frame instead of per second (frame-rate
 *    dependent) or by a quantised clock shows rate ratios far from 1 ("uneven": outside 0.5 .. 2), and its RMS of
 *    log2(rate ratio) exceeds the RMS of log2(distance ratio). */
#include "hw.h"
#include "perf.h"

#include <math.h>
#include <stdlib.h>
#include <windows.h>

#define MAXI (1 << 17)
#define HBITS 18
#define ARENA (1 << 22)                          /* floats for the motion features (camera, world, bones) */
#define MAXF 384                                 /* features per item (bones: 3 per bone after the first) */

typedef struct {
    uint64_t key;          /* hash of the group and the destination */
    uint64_t group;        /* static mesh address << 20 | occurrence, or a group without one */
    uint32_t dest;         /* VU destination (+ FLG 0x8000) | UNPACK command << 16 (| ordinal << 24) */
    uint64_t hash;
    uint32_t last_frame;   /* probe frame it was last seen */
    uint32_t run;          /* frames unchanged since its last change */
    uint32_t seen, changed, steps, cls;
    uint32_t steprun[5];   /* short repeat runs of 1..4 frames between two changes */
    uint32_t moved_before;
    /* motion */
    int32_t foff;          /* features in the arena (-1 = none) */
    uint32_t nfeat, have_feat;
    float prev_d, prev_r;  /* distance / rate of the previous transition (-1 = none) */
    uint32_t pairs, uneven;
    double lr2, ld2;
} item;

static item items[MAXI];
static int32_t table[1 << HBITS];
static uint32_t nitems, frame_no, arena_used;
static float* arena;
static int on = -1;
static double t_from, t_to = 1e30;
static LARGE_INTEGER qf, q0;
static FILE* csv;
static float frame_dt;
static int measuring;

enum { C_CAM, C_WORLD, C_FADE, C_LIGHT, C_BONES, C_HDR, C_PART, C_OTHER, NCLS };
static const char* cname[NCLS] = { "camera", "world matrix", "fade/LOD (VU 8)", "lights (0x15-0x20)", "bones (0x21+)",
                                   "header other", "groups without a mesh", "in-mesh per-frame" };
static uint64_t cls_seen[NCLS], cls_changed[NCLS], cls_steps[NCLS], cls_rep[NCLS], cls_pairs[NCLS], cls_uneven[NCLS];
static double cls_lr2[NCLS], cls_ld2[NCLS], cls_lag[NCLS][3];   /* (lag k: rates from the dt of k frames earlier) */
static float dt_hist[4];                         /* the last frames' dt (dt_hist[frame_no & 3]) */
static float big_root, big_pose;                 /* the frame's largest bone palette (Sly, usually): root / pose rate */
static uint32_t big_n;

static void reset_table(void) {
    memset(table, 0, sizeof table);
    nitems = 0;
    arena_used = 0;
}

static item* lookup(uint64_t key) {
    uint32_t h = (uint32_t)((key * 0x9E3779B97F4A7C15ull) >> (64 - HBITS));
    for (uint32_t n = 0; n < (1u << HBITS); n++, h = (h + 1) & ((1u << HBITS) - 1)) {
        int32_t i = table[h];
        if (i == 0) {
            if (nitems >= MAXI - 1) {        /* full (keys that churn): start over */
                reset_table();
                fprintf(stderr, "[anim] item table full: reset\n");
                return NULL;
            }
            table[h] = (int32_t)++nitems;
            item* it = &items[nitems];
            memset(it, 0, sizeof *it);
            it->key = key;
            it->last_frame = ~0u;
            it->foff = -1;
            it->prev_d = it->prev_r = -1.0f;
            return it;
        }
        if (items[i].key == key) return &items[i];
    }
    return NULL;
}

/* pending items of this frame (waiting for their group's key) */
typedef struct { uint32_t dest, cls, nw; uint64_t hash; uint32_t src; const float* data; } pend;
static pend pending[4096];
static uint32_t npend, frame_items, frame_changed, cam_changed;

static uint32_t occ_key[8192], occ_n[8192], nocc;
static uint32_t occurrence(uint32_t addr) {
    for (uint32_t i = 0; i < nocc; i++) if (occ_key[i] == addr) return ++occ_n[i];
    if (nocc < 8192) { occ_key[nocc] = addr; occ_n[nocc++] = 1; }
    return 1;
}

static int finite4(const float* v, int n) {
    for (int i = 0; i < n; i++) if (!isfinite(v[i]) || fabsf(v[i]) > 1e7f) return 0;
    return 1;
}

/* motion features of an item's data; returns their number (0 = none) */
static uint32_t features(const pend* p, float* f, float* root) {
    *root = 0;
    if (p->cls == C_CAM || p->cls == C_WORLD) {
        if (p->nw < 16 || !finite4(p->data, 16)) return 0;
        static const int rot[9] = { 0, 1, 2, 4, 5, 6, 8, 9, 10 };   /* rotation rows (x 100: a 1% turn ~ 1 unit) */
        for (int i = 0; i < 9; i++) f[i] = p->data[rot[i]] * 100.0f;
        f[9] = p->data[12]; f[10] = p->data[13]; f[11] = p->data[14];
        return 12;
    }
    if (p->cls == C_BONES) {
        uint32_t nb = p->nw / 16;
        if (nb < 2) return 0;
        if (nb > (MAXF - 3) / 3 + 1) nb = (MAXF - 3) / 3 + 1;   /* (the last 3 floats: the root's position) */
        const float* b0 = p->data;
        if (!finite4(b0, 16)) return 0;
        uint32_t n = 0;
        for (uint32_t i = 1; i < nb; i++) {
            const float* b = p->data + 16 * i;
            if (!finite4(b + 12, 3)) continue;
            float dx = b[12] - b0[12], dy = b[13] - b0[13], dz = b[14] - b0[14];
            /* in the first bone's frame (its rows; rotation rows as in the world matrix layout) */
            f[n++] = dx * b0[0] + dy * b0[1] + dz * b0[2];
            f[n++] = dx * b0[4] + dy * b0[5] + dz * b0[6];
            f[n++] = dx * b0[8] + dy * b0[9] + dz * b0[10];
        }
        *root = 0;
        return n;
    }
    return 0;
}

static void motion(item* it, const pend* p, int consecutive) {
    float f[MAXF], root;
    uint32_t n = features(p, f, &root);
    if (!n) return;
    if (it->foff < 0 || it->nfeat != n) {
        if (arena_used + MAXF > ARENA) return;
        it->foff = (int32_t)arena_used;
        arena_used += MAXF;
        it->nfeat = n;
        it->have_feat = 0;
    }
    float* prev = arena + it->foff;
    if (it->have_feat && consecutive && frame_dt > 0) {
        double s = 0;
        for (uint32_t i = 0; i < n; i++) { double d = (double)f[i] - (double)prev[i]; s += d * d; }
        float d = (float)sqrt(s), r = d / frame_dt;
        if (p->cls == C_BONES && n >= 3 * big_n && measuring) {
            big_n = n / 3;
            big_pose = r;
            const float* b0 = p->data;
            float rx = b0[12] - prev[MAXF - 3], ry = b0[13] - prev[MAXF - 2], rz = b0[14] - prev[MAXF - 1];
            big_root = sqrtf(rx * rx + ry * ry + rz * rz) / frame_dt;
        }
        const float eps = 1e-3f;
        if (measuring && it->prev_d > eps && d > eps) {
            double lr = log2((double)r / (double)it->prev_r), ld = log2((double)d / (double)it->prev_d);
            it->pairs++;
            it->lr2 += lr * lr;
            it->ld2 += ld * ld;
            cls_pairs[p->cls]++;
            cls_lr2[p->cls] += lr * lr;
            cls_ld2[p->cls] += ld * ld;
            if (fabs(lr) > 1.0) { it->uneven++; cls_uneven[p->cls]++; }
            for (int k = 0; k < 3; k++) {
                double a = dt_hist[(frame_no - k) & 3], b = dt_hist[(frame_no - 1 - k) & 3];
                if (a > 0 && b > 0) { double l = log2(((double)d / a) / ((double)it->prev_d / b)); cls_lag[p->cls][k] += l * l; }
            }
        }
        it->prev_d = d;
        it->prev_r = r;
    } else {
        it->prev_d = it->prev_r = -1.0f;
    }
    memcpy(prev, f, n * sizeof(float));
    if (p->cls == C_BONES && p->nw >= 16) { prev[MAXF - 3] = p->data[12]; prev[MAXF - 2] = p->data[13]; prev[MAXF - 1] = p->data[14]; }
    it->have_feat = 1;
}

static void commit(uint64_t group) {
    for (uint32_t i = 0; i < npend; i++) {
        pend* p = &pending[i];
        uint64_t key = (group * 0x9E3779B97F4A7C15ull) ^ p->dest;
        item* it = lookup(key);
        if (!it) continue;
        if (it->last_frame == frame_no) continue;   /* (the same key twice in a frame: keep the first) */
        it->group = group;
        it->dest = p->dest;
        int consecutive = it->last_frame + 1 == frame_no, changed = 1;
        if (consecutive) changed = it->hash != p->hash;
        else { it->run = 0; it->moved_before = 0; }
        it->hash = p->hash;
        it->cls = p->cls;
        it->last_frame = frame_no;
        frame_items++;
        if (p->data && (p->cls == C_WORLD || p->cls == C_BONES || (p->cls == C_CAM && (p->dest & 0x3FF) == 6)))
            motion(it, p, consecutive);
        if (!measuring) {
            if (changed) { it->run = 0; it->moved_before = 1; } else it->run++;
            continue;
        }
        it->seen++;
        cls_seen[p->cls]++;
        if (changed) {
            frame_changed++;
            if (p->cls == C_CAM) cam_changed = 1;
            it->changed++;
            cls_changed[p->cls]++;
            if (it->moved_before && it->run >= 1 && it->run <= 4) {   /* a short pause between two changes: a step */
                it->steps++;
                it->steprun[it->run]++;
                cls_steps[p->cls]++;
            }
            it->run = 0;
            it->moved_before = 1;
        } else {
            it->run++;
            cls_rep[p->cls]++;
        }
    }
    npend = 0;
}

/* Per-frame data lives in the game's DMA arena / globals (below 0x500000 in Sly 2: the frame's chain, its CALLed header
 * packets 0x30xxxx, the frame globals 0x2DFxxx); static mesh DMA in level RAM above it. */
#define DYN(a) ((a) < 0x00500000u)

static uint64_t hash64(const uint32_t* w, uint32_t n) {
    uint64_t h = 0x9E3779B97F4A7C15ull ^ n;
    for (uint32_t i = 0; i < n; i++) { h ^= w[i]; h *= 0xFF51AFD7ED558CCDull; h ^= h >> 29; }
    return h;
}

static void collect(uint32_t tadr) {
    nocc = npend = 0;
    uint32_t stack[2], sp = 0, skip = 0, cycle = 0x0101, ngroup = 0, in_static = 0, sord = 0;
    uint64_t sgroup = 0;
    int started = 0;
    for (int n = 0; n < 400000; n++) {
        const uint8_t* p = hw_dma_ptr(tadr, 16);
        if (!p) break;
        uint64_t t;
        memcpy(&t, p, 8);
        uint32_t qwc = (uint32_t)t & 0xFFFF, id = (uint32_t)(t >> 28) & 7, addr = (uint32_t)(t >> 32) & 0xFFFFFFF0u;
        if (id == 5 && sp == 0) {
            if (!DYN(addr)) {                    /* a static mesh: the per-frame data before it is its object's */
                sgroup = ((uint64_t)addr << 20) | occurrence(addr);
                commit(sgroup);
                in_static = 1;
                sord = 0;
            } else in_static = 0;
        }
        uint32_t data = (id == 0 || id == 3 || id == 4) ? addr : tadr + 16, next = tadr + 16 + qwc * 16;
        uint8_t* d = qwc ? hw_dma_ptr(data, qwc * 16) : NULL;
        if (d) {
            uint32_t* w = (uint32_t*)d, nw = qwc * 4, i = 0;
            if (skip) { uint32_t s = skip < nw ? skip : nw; i = s; skip -= s; }
            while (i < nw) {
                uint32_t code = w[i++], cmd = (code >> 24) & 0x7F, num = (code >> 16) & 0xFF, imm = code & 0xFFFF, len = 0;
                if (cmd >= 0x60) {
                    uint32_t vn = (cmd >> 2) & 3, vl = cmd & 3, nn = num ? num : 256;
                    uint32_t cl = cycle & 0xFF, wl = (cycle >> 8) & 0xFF;
                    uint32_t nin = (!wl || wl <= cl) ? nn : (nn / wl) * cl + (nn % wl < cl ? nn % wl : cl);
                    uint32_t vb = (vl == 3) ? 2 : (4u >> vl) * (vn + 1);
                    len = (nin * vb + 3) / 4;
                    uint32_t va = imm & 0x3FF, take = len < nw - i ? len : nw - i;
                    uint32_t dest = (imm & 0x83FF) | ((uint32_t)cmd << 16);
                    int v432 = vn == 3 && vl == 0 && !(cmd & 0x10);
                    if (sp > 0 && in_static) {
                        /* inside a static mesh: only unpacks of per-frame memory (REFs into the frame's arena) */
                        if (DYN(data) && npend < 4096) {
                            pend* pp = &pending[npend++];
                            pp->dest = dest | (++sord << 24);
                            pp->cls = C_OTHER;
                            pp->hash = hash64(w + i, take);
                            pp->src = 0;
                            pp->data = NULL;
                            pp->nw = take;
                            commit(sgroup);
                        }
                    } else if (npend < 4096) {
                        uint32_t c;
                        if (!started && (va == 2 || va == 6)) c = C_CAM;
                        else if (va == 0 && v432 && nn == 4) c = C_WORLD;
                        else if (va == 8) c = C_FADE;
                        else if (va >= 0x15 && va <= 0x20) c = C_LIGHT;
                        else if (va >= 0x21 && nn >= 8 && (nn & 3) == 0 && v432) c = C_BONES;
                        else c = C_HDR;
                        pend* pp = &pending[npend++];
                        pp->dest = dest;
                        pp->cls = c;
                        pp->hash = hash64(w + i, take);
                        pp->src = (id == 3 || id == 4) && !DYN(data) ? data : 0;
                        pp->data = v432 ? (const float*)(w + i) : NULL;
                        pp->nw = take;
                    }
                } else {
                    switch (cmd) {
                    case 0x20: len = 1; break;
                    case 0x30: case 0x31: len = 4; break;
                    case 0x4A: len = (num ? num : 256) * 2; break;
                    case 0x50: case 0x51: len = (imm ? imm : 65536) * 4; break;
                    case 0x01: cycle = imm; break;
                    case 0x14: case 0x15: case 0x17:
                        if (!started) { commit(0xFFFFFull << 20); started = 1; }   /* the frame globals (camera) */
                        else if (npend && !in_static) {
                            /* a group drawn without a static mesh: particles, EE-built geometry */
                            uint32_t src = 0;
                            for (uint32_t k = 0; k < npend && !src; k++) src = pending[k].src;
                            for (uint32_t k = 0; k < npend; k++) if (pending[k].cls != C_CAM) pending[k].cls = C_PART;
                            commit(src ? (0xE000000ull << 20) | src : (0xD000000ull << 20) | ++ngroup);
                        }
                        break;
                    default: break;
                    }
                }
                uint32_t take = len < nw - i ? len : nw - i;
                i += take;
                skip = len - take;
            }
        }
        int stop = 0;
        switch (id) {
        case 0: stop = 1; break;
        case 1: tadr = next; break;
        case 2: tadr = addr; break;
        case 3: case 4: tadr += 16; break;
        case 5: if (sp < 2) stack[sp++] = next; tadr = addr; break;
        case 6: if (sp) tadr = stack[--sp]; else stop = 1; if (sp == 0) in_static = 0; break;
        default: stop = 1; break;
        }
        if (stop) break;
    }
    npend = 0;                                    /* (left over: no group) */
}

static const char* fmt_name(uint32_t cmd) {
    static const char* f[16] = { "S-32", "S-16", "S-8", "?", "V2-32", "V2-16", "V2-8", "?", "V3-32", "V3-16", "V3-8", "?",
                                 "V4-32", "V4-16", "V4-8", "V4-5" };
    return f[cmd & 0xF];
}

static void report(void) {
    if (!on || !frame_no) return;
    fprintf(stderr, "[anim] summary (repeat / step: identical data in consecutive frames / 1..4 such frames between changes; "
                    "pairs: consecutive moving transitions; uneven: rate ratio outside 0.5..2):\n");
    for (int c = 0; c < NCLS; c++) {
        if (!cls_seen[c]) continue;
        fprintf(stderr, "[anim]   %-22s seen %8llu changed %5.1f%% repeated %5.1f%% steps %6llu (%.3f%%)",
                cname[c], (unsigned long long)cls_seen[c], 100.0 * (double)cls_changed[c] / (double)cls_seen[c],
                100.0 * (double)cls_rep[c] / (double)cls_seen[c], (unsigned long long)cls_steps[c],
                100.0 * (double)cls_steps[c] / (double)cls_seen[c]);
        if (cls_pairs[c])
            fprintf(stderr, " | pairs %llu uneven %.3f%% rms log2 rate ratio %.3f (distance %.3f; with the dt of 1 / 2 frames earlier %.3f / %.3f)",
                    (unsigned long long)cls_pairs[c], 100.0 * (double)cls_uneven[c] / (double)cls_pairs[c], sqrt(cls_lr2[c] / (double)cls_pairs[c]),
                    sqrt(cls_ld2[c] / (double)cls_pairs[c]), sqrt(cls_lag[c][1] / (double)cls_pairs[c]), sqrt(cls_lag[c][2] / (double)cls_pairs[c]));
        fprintf(stderr, "\n");
    }
    {                                            /* groups without a mesh (particles, EE-built geometry) by destination */
        struct { uint32_t dest; uint64_t seen, changed, steps; } agg[32];
        int na = 0;
        for (uint32_t i = 1; i <= nitems; i++) {
            item* it = &items[i];
            if (it->cls != C_PART || !it->seen) continue;
            uint32_t d = it->dest & 0x7FFFFF;
            int k = 0;
            while (k < na && agg[k].dest != d) k++;
            if (k == na) { if (na == 32) continue; agg[na].dest = d; agg[na].seen = agg[na].changed = agg[na].steps = 0; na++; }
            agg[k].seen += it->seen; agg[k].changed += it->changed; agg[k].steps += it->steps;
        }
        for (int k = 0; k < na; k++)
            if (agg[k].seen > 1000)
                fprintf(stderr, "[anim]     no-mesh dest %03X%s %-5s seen %8llu changed %5.1f%% steps %.3f%%\n", agg[k].dest & 0x3FF,
                        (agg[k].dest & 0x8000) ? "+TOPS" : "", fmt_name(agg[k].dest >> 16), (unsigned long long)agg[k].seen,
                        100.0 * (double)agg[k].changed / (double)agg[k].seen, 100.0 * (double)agg[k].steps / (double)agg[k].seen);
    }
    static uint32_t shown_i[40];
    for (int pass = 0; pass < 2; pass++) {       /* the worst steppers, then the most uneven movers */
        int nshown = 0;
        for (int shown = 0; shown < 15; shown++) {
            uint32_t best = 0, bs = 0;
            for (uint32_t i = 1; i <= nitems; i++) {
                item* it = &items[i];
                uint32_t s = pass == 0 ? it->steps : it->uneven;
                if (s < 8 || it->seen < 60 || s <= bs) continue;
                int dup = 0;
                for (int k = 0; k < nshown; k++) dup |= shown_i[k] == i;
                if (!dup) { bs = s; best = i; }
            }
            if (!best) break;
            shown_i[nshown++] = best;
            item* it = &items[best];
            uint64_t g = it->group;
            fprintf(stderr, "[anim]   %s: group %07llX#%u dest %03X%s %s (%s): seen %u changed %u steps %u (runs 1/2/3/4: %u %u %u %u)",
                    pass == 0 ? "stepper" : "uneven", (unsigned long long)(g >> 20), (unsigned)(g & 0xFFFFF), (unsigned)(it->dest & 0x3FF),
                    (it->dest & 0x8000) ? "+TOPS" : "", fmt_name((it->dest >> 16) & 0x7F), cname[it->cls], it->seen, it->changed,
                    it->steps, it->steprun[1], it->steprun[2], it->steprun[3], it->steprun[4]);
            if (it->pairs) fprintf(stderr, " pairs %u uneven %u rms rate %.3f dist %.3f", it->pairs, it->uneven,
                                   sqrt(it->lr2 / it->pairs), sqrt(it->ld2 / it->pairs));
            fprintf(stderr, "\n");
        }
    }
    fflush(stderr);
}

void anim_probe_built(ps2_ctx* ctx) {
    if (on < 0) {
        const char* e = getenv("PS2_ANIM_PROBE");
        on = e != NULL;
        if (!on) return;
        arena = (float*)calloc(ARENA, sizeof(float));
        if (!arena) { on = 0; return; }
        t_from = atof(e);
        const char* c = strchr(e, ':');
        if (c) t_to = atof(c + 1);
        QueryPerformanceFrequency(&qf);
        QueryPerformanceCounter(&q0);
        FILETIME cr, ex, k, u, nowft;            /* (seconds from the process start, not from the first frame) */
        if (GetProcessTimes(GetCurrentProcess(), &cr, &ex, &k, &u)) {
            GetSystemTimePreciseAsFileTime(&nowft);
            ULARGE_INTEGER a, b;
            a.LowPart = cr.dwLowDateTime; a.HighPart = cr.dwHighDateTime;
            b.LowPart = nowft.dwLowDateTime; b.HighPart = nowft.dwHighDateTime;
            if (b.QuadPart > a.QuadPart) q0.QuadPart -= (LONGLONG)((double)(b.QuadPart - a.QuadPart) * 1e-7 * (double)qf.QuadPart);
        }
        const char* f = getenv("PS2_ANIM_PROBE_CSV");
        if (f) {
            csv = fopen(f, "w");
            if (csv) fprintf(csv, "frame,ms,game_t,dt,items,changed,camera_changed,root_speed,pose_speed,vblank,qpc_ms,ee_mcyc,gswait_mt,idle_mt\n");
        }
        atexit(report);
        fprintf(stderr, "[anim] motion probe from %.1f s\n", t_from);
    }
    if (!on) return;
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    double s = (double)(now.QuadPart - q0.QuadPart) / (double)qf.QuadPart;
    int m = s >= t_from && s < t_to;
    static int was;
    static double last_rep;
    if (was && !m) report();
    if (m && s - last_rep >= 10.0) {             /* (cumulative; the process may be ended before the window closes) */
        if (last_rep > 0) report();
        last_rep = s;
    }
    was = m;
    measuring = m;
    frame_no++;
    frame_items = frame_changed = cam_changed = 0;
    big_n = 0;
    big_root = big_pose = 0;
    uint32_t tb = ps2_r32(ctx, 0x002DDED0u), db = ps2_r32(ctx, 0x002DDED4u);
    float gt;
    memcpy(&gt, &tb, 4);
    memcpy(&frame_dt, &db, 4);
    dt_hist[frame_no & 3] = frame_dt;
    static uint64_t gw0, id0;                    /* (PS2_PERF: the EE thread's waits for the GS / worker, idle) */
    static ULONG64 cyc0;                         /* the EE thread's CPU cycles since the last frame (probe excluded) */
    ULONG64 cyc;
    QueryThreadCycleTime(GetCurrentThread(), &cyc);
    double ee_mcyc = cyc0 ? (double)(cyc - cyc0) / 1e6 : 0;
    uint32_t fr = ps2_r32(ctx, 0x002DEB14u);
    collect(ps2_r32(ctx, fr + 0x24));
    if (csv && m)
        fprintf(csv, "%u,%.3f,%.5f,%.6f,%u,%u,%u,%.2f,%.2f,%u,%.3f,%.3f,%.3f,%.3f\n", frame_no, s * 1000.0, gt, frame_dt, frame_items, frame_changed,
                cam_changed, big_root, big_pose, ps2_vblank_count(),
                (double)now.QuadPart * 1000.0 / (double)qf.QuadPart, ee_mcyc,
                (double)(perf_state.acc[PERF_GSWAIT] - gw0) / 1e6, (double)(perf_state.acc[PERF_IDLE] - id0) / 1e6);
    gw0 = perf_state.acc[PERF_GSWAIT];
    id0 = perf_state.acc[PERF_IDLE];
    QueryThreadCycleTime(GetCurrentThread(), &cyc0);
}
