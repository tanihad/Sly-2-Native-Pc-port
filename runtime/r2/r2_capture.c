/* R2 on the EE thread: the render-list hooks (notes/modern-renderer.md 2.2; recomp/patches.py "r2m_*").
 *
 *   r2_cap_alloc  jr $ra of the render-list allocator f_001CD998: the entry ($v0) comes from an object's submitter.
 *                 Entries the static world tree (0x1D5808) writes itself never pass here: R1's native candidates.
 *   r2_cap_entry  f_00157FA0, before 0x158378 (after the render class switch, before the entry's DMA CALLs are
 *                 written): $s2 = entry {+0 priority, +4 sort key, +8 CALL #1, +0xC CALL #2}, $s0 = priority,
 *                 $s1 = render class, $s5 -> the sorted pointer array, $s4 = entries left. $sp = f_00157FA0's frame:
 *                 VU 0 / VU 1 (screen and depth constants) at +0x8160 / +0x8170, VU 2..5 (world -> clip) at +0x00.
 *   r2_cap_done   before 0x1583FC (after the last class's end function): the frame's chain is complete.
 *
 * A candidate entry (static world, or (r2-m2) a glob prop: an allocator entry with a header and a mesh DMA whose world
 * matrix no outline entry of the frame uses; render class 0 = the main VU1 program; a level not blocked) whose mesh DMA
 * decodes (r2_mesh.c; once per address and level, under a time budget per frame) becomes native (meshes crossing the
 * VU's guard band too: R2E_CLIP, drawn by the clip pipeline):
 *   hybrid   (r2-m2) its W x C (r2_matmul_fast), fade and mesh go into this frame's scene slot (r2.h r2_slot); at the start
 *            of a run of native entries one DIRECT packet into the frame builder (DMAS 0x2DEA28, as aspect.c's hints)
 *            carries R2H_RUN (slot, run), behind VIF MSCAL 0x3AB0 + MSCAL 0 (the previous exact mesh's pending tail
 *            kicks are drawn before the native run, as in an all-exact frame, with VIF1's double-buffer parity kept);
 *            the entry's mesh CALL is zeroed (form 0, the whole static packet at +8; form 1, the mesh DMA at +0xC, the
 *            per-frame header at +8 stays: it only uploads VU constants). When the next entry will not be native, the
 *            state epilogue follows: the A+D registers of the entry's last material pass (TEX0 with its CLUT load,
 *            TEX1, CLAMP, TEST, ALPHA, FOGCOL), so exact draws after a native run start from the GS state an all-exact
 *            frame leaves. The slot is published at the frame's end (the chain is kicked after it).
 *   bracket  the CALLs stay; R2H_BEGIN + words before them, MSCAL 0x3AB0 + MSCAL 0 (the entry's own tail kicks) and
 *            R2H_END after them: the frontend sees both versions (PS2_R2_CHECK compares them).
 * Everything else is exact. Off (the default), nothing here writes anything: the GS stream is the game's own. */
#include "r2.h"
#include "ps2_runtime.h"
#include "settings.h"

#include <math.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>

int gpu_hw_active(void);                 /* gpu/gpu_hw.c */
uint32_t ps2_vblank_count(void);

#define RENDER_LIST 0x003B3980u
#define RENDER_LIST_MAX 0x2000u
#define DMAS 0x002DEA28u                 /* the frame builder (aspect.c) */
#define CLASS_TABLE 0x002BDD20u          /* priority -> render class */
#define WID_CURRENT 0x003D4A68u          /* game state blob 0x3D4A60 + 8: widCurrent (notes/warp.md) */
#define GS_HINT_REG 0x7Fu
#define MSCAL(a) (0x14000000u | ((a) >> 3))
/* (r2-m3) the main VU1 program's render classes: 0, and 11 (class 0 with FBA_1 = 1 around it: characters, the stream's
 * FBA reaches R2's segments through the GS environment) */
static int class11_on = 1;              /* PS2_R2_CLASS11=0: class 11 stays exact (diagnostics) */
#define MAINCLASS(c) ((c) == 0 || ((c) == 11 && class11_on))

volatile int r2_mode;

/* ---- the meshes of this level: DMA address -> handle (the store, r2_mesh.c, keeps the meshes per generation) ---- */
#define HASH_N 32768u
typedef struct {
    uint32_t hk[HASH_N];                 /* DMA address (0: empty, ~0: removed) */
    uint32_t hv[HASH_N];                 /* handle, or 0x80000000 | reason (decode failed) */
    uint8_t hform[HASH_N];
    uint8_t fp[HASH_N][32];              /* the first 32 bytes of the chain: content changed -> decode again */
    uint64_t hfh[HASH_N];                /* (r2-m5) failed decodes: the chain's hash then (r2_mesh_hash) */
    uint32_t hvb[HASH_N];                /* (r2-m5) and the VBlank it was last checked */
    uint32_t hby[HASH_N];                /* (r2-m5, census) and its bytes */
} mesh_map;
static mesh_map* MM;
static uint32_t cur_wid = 0xFFFFFFFFu;
static int have_gen;

static void new_generation(uint32_t wid) {
    if (!MM && !(MM = calloc(1, sizeof *MM))) return;
    memset(MM->hk, 0, sizeof MM->hk);
    r2_store_new_gen();
    cur_wid = wid;
    have_gen = 1;
}

/* ---- settings, statistics ------------------------------------------------------------------------------------------ */
static int cfg_done, env_mode = -1, check_on, levels_all, nlevels;
static uint32_t alt_from, alt_n;               /* (r2-m5) PS2_R2_ALT */
static int verify_on;                          /* (r2-m5) PS2_R2_VERIFY */
static int gclean_on = 1;                      /* (r2-m5) PS2_R2_GCLEAN (guard_clean) */
uint32_t ps2_vblank_count(void);
static int kinds_world = 1, kinds_props = 1;   /* (r2-m2) PS2_R2_KINDS=world,props */
static int lits_on = 1;                        /* (r2-m3) PS2_R2_KINDS ...,lit: lit / skinned props */
static int outlines_on = 1;                    /* (r2-m3) PS2_R2_KINDS ...,outline: outline entries generated natively */
static int outlined_native = 0;                /* (r2-m3) PS2_R2_OUTLINED=1: outlined objects native (their outlines are R4) */
static uint32_t block[32];                     /* (r2-m2) blocked levels (world ids): none known (the R2 sweep) */
static int nblock;
/* (r2-m2) PS2_R2_CLIP=1: meshes crossing the VU's guard band native through the clip pipeline. Off by default: the GPU's
 * clipping does not reproduce the VU clipper's arithmetic (its clipped fans' Z is off the triangle's plane by up to ~0.1%:
 * A/B Z gate fails on near-camera ground, ep5 hub 21% of the pixels), so these meshes stay exact */
static int clip_on = 0;
static int part_on = 1;                        /* (r2-m6) PS2_R2_PART=0: no particle span hints (particles drawn exactly) */
static int fans_on = 1;                        /* (r2-m5b) PS2_R2_FANS=0: meshes with crossing triangles stay exact */
extern volatile int gpu_ab_phase;              /* (r2-m5b) gpu_exec.c: with PS2_GPU_AB_EE=1 the clipper's entries are native only in B phases */
static int fans_ab = -1;
static int fans_now(void) {
    if (fans_ab < 0) { const char* e = getenv("PS2_GPU_AB_EE"); fans_ab = e && *e == '1'; }
    return fans_on && (!fans_ab || gpu_ab_phase != 0);
}
static uint32_t levels[32];
static double budget_ms = 3.0;
static LARGE_INTEGER qpf;

typedef struct {
    uint32_t frames, cand, native, exact_level, exact_class, exact_decode, exact_budget, exact_dmas, exact_header, exact_fade, exact_guard,
        decoded, decode_fail, bytes_hint, runs, epilogues, vif_owed, chains_kept, chains_run, exact_last, parity_unpaid, cand_props, native_props, exact_outline, outlines, outlines_parsed, clipped,
        exact_bracket, stale, guard_clean, cand_lit, native_lit, exact_lit, lit_reason[4], outline_bad, outline_decoded, outline_native, outline_exact, dmas_min_free,
        part_spans, fan_ents, fan_tris, fan_kicked, fan_qw, fan_no[7];
    double decode_ms, cap_ms, fan_ms;
    double v_native, v_exact[10];          /* (r2-m5) census */
    uint32_t reason[R2M_N];
} r2_stats;
static r2_stats st, st_report;
static int stats_on;

extern const r2_slot* (*gs_r2_slot_fn)(uint32_t index);   /* gs_draw.c: R2H_OUTLINE packets */
static void configure(void) {
    cfg_done = 1;
    gs_r2_slot_fn = r2_slot_at;
    QueryPerformanceFrequency(&qpf);
    const char* e = getenv("PS2_R2");
    if (e && *e) {
        if (!_stricmp(e, "off") || !strcmp(e, "0")) env_mode = R2_OFF;
        else if (!_stricmp(e, "hybrid") || !_stricmp(e, "on") || !strcmp(e, "1") || !_stricmp(e, "modern")) env_mode = R2_HYBRID;
        else if (!_stricmp(e, "bracket")) env_mode = R2_BRACKET;
        else fprintf(stderr, "[r2] PS2_R2='%s' is not off, hybrid or bracket: ignored\n", e);
    }
    /* (r2-m2) every level by default (the allowlist became a blocklist: block_levels, empty after the R2 sweep);
     * PS2_R2_LEVELS = an allowlist of world ids ("all": every level), PS2_R2_BLOCK = more blocked world ids */
    levels_all = 1;
    e = getenv("PS2_R2_LEVELS");
    if (e && *e && _stricmp(e, "all")) {
        levels_all = 0;
        for (const char* p = e; *p && nlevels < 32;) {
            char* end;
            unsigned long v = strtoul(p, &end, 0);
            if (end == p) break;
            levels[nlevels++] = (uint32_t)v;
            p = *end ? end + 1 : end;
        }
    }
    e = getenv("PS2_R2_BLOCK");
    if (e && *e)
        for (const char* p = e; *p && nblock < 32;) {
            char* end;
            unsigned long v = strtoul(p, &end, 0);
            if (end == p) break;
            block[nblock++] = (uint32_t)v;
            p = *end ? end + 1 : end;
        }
    e = getenv("PS2_R2_KINDS");                  /* (r2-m2) "world", "props" or both (default) */
    if (e && *e) { kinds_world = strstr(e, "world") != NULL; kinds_props = strstr(e, "prop") != NULL; lits_on = strstr(e, "lit") != NULL; outlines_on = strstr(e, "outline") != NULL; }
    e = getenv("PS2_R2_CLASS11");
    if (e && *e) class11_on = *e != '0';
    e = getenv("PS2_R2_OUTLINED");
    if (e && *e) outlined_native = *e == '1';
    e = getenv("PS2_R2_CLIP");
    if (e && *e) clip_on = *e == '1';
    e = getenv("PS2_R2_BUDGET_MS");
    if (e && *e) budget_ms = atof(e);
    e = getenv("PS2_R2_STATS");
    stats_on = e && *e && *e != '0';
    e = getenv("PS2_R2_CHECK");
    check_on = e && *e && *e != '0';
    e = getenv("PS2_R2_GCLEAN");
    if (e && *e) gclean_on = *e != '0';
    e = getenv("PS2_R2_VERIFY");
    verify_on = e && *e == '1';
    e = getenv("PS2_R2_ALT");
    if (e && *e) alt_from = (uint32_t)strtoul(e, NULL, 0);
    e = getenv("PS2_R2_PART");                   /* (r2-m6) */
    if (e && *e) part_on = *e != '0';
    e = getenv("PS2_R2_FANS");                   /* (r2-m5b) */
    if (e && *e) fans_on = *e != '0';
    if (env_mode >= 0)
        fprintf(stderr, "[r2] modern renderer: %s (PS2_R2), levels %s\n",
                env_mode == R2_HYBRID ? "hybrid" : env_mode == R2_BRACKET ? "bracket" : "off", levels_all ? "all" : "allowlist");
}

/* the effective mode for the frame being built */
static int mode_now(void) {
    if (!cfg_done) configure();
    int m = env_mode >= 0 ? env_mode : ps2_settings.renderer_modern ? R2_HYBRID : R2_OFF;
    if (m != R2_OFF && !gpu_hw_active()) m = R2_OFF;     /* only the GPU renderer can draw R2's segments */
    /* (r2-m5) PS2_R2_ALT=<vblank>: from that VBlank on, hybrid frames alternate with all-exact ones (the hybrid check,
     * scripts/r2_hcheck.ps1: consecutive pictures of a still scene; whatever only hybrid frames show alternates) */
    if (alt_from && m == R2_HYBRID && ps2_vblank_count() >= alt_from && (alt_n++ & 1)) m = R2_OFF;
    r2_mode = m;
    return m;
}

void r2_set_mode(int mode) { (void)mode; }

static double now_ms(void) {
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return (double)t.QuadPart * 1000.0 / (double)qpf.QuadPart;
}

/* ---- per frame ---------------------------------------------------------------------------------------------------------- */
static int fr_open;                       /* an entry of this frame has been seen */
static int fr_mode;                       /* the mode for the whole frame (decided at its first entry) */
static int fr_level_ok, fr_model_ok, fr_block_sent;
static uint32_t fr_serial;
static r2_frame_block fr_block;
static float fr_vu10[4];                  /* (r2-m3) the frame's VU 10 (fog / brightness) */
static double fr_decode_ms;
static uint8_t alloc_mark[RENDER_LIST_MAX];   /* entries made by the allocator this frame */
static r2_slot* SL;                       /* (r2-m2) the scene slot ring (hybrid; r2_mesh.c r2_slot_ring) */
static r2_slot* fr_slot;                  /* this frame's slot (hybrid; NULL: none) */
static int prev_native;                   /* the previous entry was native (a run is open) */
static int prev_class = -1;
static int bracket_open;                  /* bracket mode: the previous entry's END is due */
static int part_open;                    /* (r2-m6) an R2H_PART 1 was written this frame and its end is due */
static int mark_2d;                      /* (r2-m8) the frame's R2H_MARK 1 (2D class begins) was written */
static int epi_due;
static int tail_owed;                    /* (r2-flicker) a kept chain's pending packet (drop_tail) */
static uint32_t parity_owed;             /* (r2-flicker) dropped chains' MSCALs mod 2 not paid yet (drop_chain; reset per frame) */
static void cpu_ab_frame(void);                       /* hybrid: an epilogue is owed before the next exact entry */
static struct { uint32_t set, cycle, mode, mask, row[4], col[4], base, ofst, flips; } VP;   /* (r2-flicker) VIF1 state owed (flush_vif) */
static r2_pass epi_pass;

void r2_cap_alloc(ps2_ctx* ctx) {
    uint32_t i = (ctx->r[2].uw[0] - RENDER_LIST) / 16u;
    if (i < RENDER_LIST_MAX) alloc_mark[i] = 1;
}

/* ---- the frame builder -------------------------------------------------------------------------------------------- */
/* Appends one quadword of VIF codes (vif[0..2] then DIRECT n) and n quadwords of GIF data (a PACKED A+D tag and the
 * pairs) at the write position, inside a CNT of its own when none is open. 0: it cannot be written now. */
static uint32_t put_reserve;             /* (r2-m3) bytes of the frame builder the write must leave free */
#define BXQ_MAX 256u
static uint64_t bxq_hash[BXQ_MAX];       /* (r2-m3, bracket mode) the extra blocks written this frame */
static uint32_t bxq_n;
static int dmas_put(ps2_ctx* ctx, uint32_t v0, uint32_t v1, const uint64_t* ad, uint32_t npairs) {
    uint32_t end = ps2_r32(ctx, DMAS + 0x00), cnt = ps2_r32(ctx, DMAS + 0x08), cur = ps2_r32(ctx, DMAS + 0x0C);
    uint32_t vif_words = ps2_r32(ctx, DMAS + 0x10), gif_open = ps2_r32(ctx, DMAS + 0x14);
    if (gif_open || ((cur & 15) && !vif_words) || !npairs || npairs > 120) return 0;
    uint32_t nqw = 2 + npairs;                          /* VIF quadword, GIF tag, pairs */
    uint32_t pad = (16 - (cur & 15)) & 15;
    uint32_t need = pad + (nqw + (cnt ? 0u : 1u)) * 16u;
    if (cur + need + put_reserve > end) return 0;
    for (; cur & 15; cur += 4) ps2_w32(ctx, cur, 0);
    if (!cnt) {
        ps2_w64(ctx, cur, 0x10000000ull | nqw);         /* DMA CNT, QWC nqw; VIF NOP NOP */
        ps2_w64(ctx, cur + 8, 0);
        cur += 16;
    }
    ps2_w32(ctx, cur, v0);
    ps2_w32(ctx, cur + 4, v1);
    ps2_w32(ctx, cur + 8, 0);
    ps2_w32(ctx, cur + 12, 0x50000000u | (npairs + 1));  /* DIRECT */
    ps2_w64(ctx, cur + 16, (uint64_t)npairs | (1ull << 15) | (1ull << 60));   /* NLOOP, EOP, PACKED, NREG 1 */
    ps2_w64(ctx, cur + 24, 0xE);                        /* A+D */
    cur += 32;
    for (uint32_t i = 0; i < npairs; i++, cur += 16) {
        ps2_w64(ctx, cur, ad[2 * i]);
        ps2_w64(ctx, cur + 8, ad[2 * i + 1]);
    }
    ps2_w32(ctx, DMAS + 0x0C, cur);
    st.bytes_hint += need;
    return 1;
}

/* (r2-flicker) VIF codes only (n words, padded with NOPs to whole quadwords) at the write position, as dmas_put */
static int dmas_vif(ps2_ctx* ctx, const uint32_t* vw, uint32_t n) {
    uint32_t end = ps2_r32(ctx, DMAS + 0x00), cnt = ps2_r32(ctx, DMAS + 0x08), cur = ps2_r32(ctx, DMAS + 0x0C);
    uint32_t vif_words = ps2_r32(ctx, DMAS + 0x10), gif_open = ps2_r32(ctx, DMAS + 0x14);
    if (gif_open || ((cur & 15) && !vif_words) || !n || n > 64) return 0;
    uint32_t nqw = (n + 3) / 4;
    uint32_t pad = (16 - (cur & 15)) & 15;
    uint32_t need = pad + (nqw + (cnt ? 0u : 1u)) * 16u;
    if (cur + need + put_reserve > end) return 0;
    for (; cur & 15; cur += 4) ps2_w32(ctx, cur, 0);
    if (!cnt) {
        ps2_w64(ctx, cur, 0x10000000ull | nqw);         /* DMA CNT, QWC nqw; VIF NOP NOP */
        ps2_w64(ctx, cur + 8, 0);
        cur += 16;
    }
    for (uint32_t i = 0; i < nqw * 4; i++, cur += 4) ps2_w32(ctx, cur, i < n ? vw[i] : 0);
    ps2_w32(ctx, DMAS + 0x0C, cur);
    st.bytes_hint += need;
    return 1;
}

static uint32_t f2u(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }

/* A+D pairs of the hint stream */
typedef struct { uint64_t p[2 * 64]; uint32_t n; } adlist;
static void ad_hint(adlist* l, uint32_t kind, uint32_t arg, uint32_t value) {
    if (l->n >= 64) return;
    l->p[2 * l->n] = r2h_make(kind, arg, value);
    l->p[2 * l->n + 1] = GS_HINT_REG;
    l->n++;
}
static void ad_reg(adlist* l, uint32_t reg, uint64_t v) {
    if (l->n >= 64) return;
    l->p[2 * l->n] = v;
    l->p[2 * l->n + 1] = reg;
    l->n++;
}
static void ad_epilogue(adlist* l, const r2_pass* P) {
    ad_reg(l, 0x06, P->tex0);            /* TEX0_1 (CLD 1: the CLUT buffer as the last material left it) */
    ad_reg(l, 0x14, P->tex1);
    ad_reg(l, 0x08, P->clamp);
    ad_reg(l, 0x47, P->test);
    ad_reg(l, 0x42, P->alpha);
    ad_reg(l, 0x3D, P->fogcol);
}

/* (r2-m2) Objects with cel outlines stay exact until R4 (their outline lines tie in Z with their mesh,
 * notes/modern-renderer.md 7 R2): the world matrices the frame's outline entries (render class 1) upload. A prop whose
 * matrix is among them belongs to an outlined object. */
#define OUTL_MAX 128
static float outl_w[OUTL_MAX][16];
static int n_outl, outl_unparsed;

/* (r2-m3) skinned objects upload an identity world matrix: their outline entries are recognised by the bones instead.
 * Every translation row (w = 1.0) an outline header uploads goes into a set; a skinned mesh whose first bone's
 * translation is in it belongs to an outlined object (the EE computes one palette per object and frame: both copies
 * have the same bits). */
#define OQ_N 8192u
static uint64_t oq_key[OQ_N];
static uint32_t oq_gen[OQ_N], oq_cur = 1;
static uint64_t qhash(const uint32_t* q) {
    uint64_t h = 0xCBF29CE484222325ull;
    for (int i = 0; i < 4; i++) { h ^= q[i]; h *= 0x100000001B3ull; h ^= h >> 31; }
    return h ? h : 1;
}
static void oq_add(const uint32_t* q) {
    uint64_t k = qhash(q);
    for (uint32_t i = (uint32_t)k & (OQ_N - 1), n = 0; n < OQ_N; n++, i = (i + 1) & (OQ_N - 1))
        if (oq_gen[i] != oq_cur || oq_key[i] == k) { oq_gen[i] = oq_cur; oq_key[i] = k; return; }
}
static int oq_has(const uint32_t* q) {
    uint64_t k = qhash(q);
    for (uint32_t i = (uint32_t)k & (OQ_N - 1), n = 0; n < OQ_N && oq_gen[i] == oq_cur; n++, i = (i + 1) & (OQ_N - 1))
        if (oq_key[i] == k) return 1;
    return 0;
}

/* ---- (r2-m3, R4) outline entries: the outline program's work done here (r2_outline.c), its packets in the frame's
 * slot, an R2H_OUTLINE hint in the chain (the GS thread decodes them in place), the entry's mesh CALL dropped. A script
 * per mesh DMA (r2_outline_decode), checked once to read only what the header and the chain write. ------------------ */
#define OM_N 2048u
typedef struct { uint32_t addr; int bad; r2_oscript* s; uint8_t fp[32]; } om_ent;
static om_ent* OM;
static uint8_t om_native[RENDER_LIST_MAX];  /* this frame: the outline entry at this index is generated here */
static uint8_t om_buf[1u << 18], om_buf2[1u << 18];

static void om_reset(void) {
    if (!OM) return;
    for (uint32_t i = 0; i < OM_N; i++) { r2_outline_free(OM[i].s); OM[i].s = NULL; OM[i].addr = 0; }
}
/* the script of the outline entry (header c1 just parsed: r2_header_qw), NULL when it stays exact */
static r2_oscript* outline_for(uint32_t c1, uint32_t c2) {
    if (!OM && !(OM = calloc(OM_N, sizeof *OM))) return NULL;
    if (!c2 || (c2 & 0x80000000u) || c2 + 64 > PS2_RAM_SIZE) return NULL;
    const uint8_t* head = ps2_ram + (c2 & 0x1FFFFF0u);
    uint32_t h = (c2 * 2654435761u) >> 21;
    for (uint32_t n = 0; n < OM_N; n++, h = (h + 1) & (OM_N - 1)) {
        om_ent* e = &OM[h];
        if (e->addr == c2) {
            if (!memcmp(e->fp, head, 32) && (e->bad || r2_outline_same(e->s, ps2_ram))) return e->bad ? NULL : e->s;   /* (r2-m5) the whole chain */
            r2_outline_free(e->s); e->s = NULL; e->addr = 0;      /* (content changed: decoded again) */
        }
        if (!e->addr) {
            e->addr = c2;
            memcpy(e->fp, head, 32);
            e->bad = r2_outline_decode(ps2_ram, c1, c2, &e->s) != R2M_OK;
            if (!e->bad) {                                         /* the script reads only what is written */
                uint32_t n1 = 0, n2 = 0;
                e->bad = !r2_outline_exec(e->s, r2_header_qw, &fr_block, 0u, om_buf, sizeof om_buf, &n1) ||
                         !r2_outline_exec(e->s, r2_header_qw, &fr_block, 0xA5A5A5A5u, om_buf2, sizeof om_buf2, &n2) ||
                         n1 != n2 || memcmp(om_buf, om_buf2, n1);
            }
            if (e->bad) { r2_outline_free(e->s); e->s = NULL; st.outline_bad++; }
            else st.outline_decoded++;
            return e->bad ? NULL : e->s;
        }
    }
    return NULL;
}

static void collect_outlines(ps2_ctx* ctx) {
    n_outl = 0;
    outl_unparsed = 0;
    if (!++oq_cur) oq_cur = 1;
    memset(om_native, 0, sizeof om_native);
    uint32_t left = ctx->r[20].uw[0], p = ctx->r[21].uw[0];   /* $s4 entries left (this one included), $s5 -> its pointer */
    if (left > RENDER_LIST_MAX) left = RENDER_LIST_MAX;
    for (uint32_t i = 0; i < left; i++) {
        uint32_t e = ps2_r32(ctx, p + 4 * i);
        if (e < RENDER_LIST || e >= RENDER_LIST + RENDER_LIST_MAX * 16) continue;
        uint32_t prio = ps2_r32(ctx, e);
        if (prio > 25 || ps2_r32(ctx, CLASS_TABLE + prio * 4) != 1) continue;
        uint32_t c1 = ps2_r32(ctx, e + 8);
        float w[16], vu8[4];
        st.outlines++;
        if (!c1 || !r2_header_parse(ps2_ram, c1, w, vu8)) { outl_unparsed++; continue; }
        st.outlines_parsed++;
        /* (r2-m3) an outline generated here does not keep its object exact */
        if (outlines_on && fr_model_ok && outline_for(c1, ps2_r32(ctx, e + 12))) {
            om_native[(e - RENDER_LIST) / 16u] = 1;
            continue;
        }
        if (n_outl < OUTL_MAX) memcpy(outl_w[n_outl++], w, sizeof w);
        for (uint32_t q = 9; q < R2_HQ_MAX; q++) {           /* (r2-m3) the bones' translation rows */
            const uint32_t* v = r2_header_qw(q);
            if (v && v[3] == 0x3F800000u) oq_add(v);
        }
    }
}

static int outlined(const float w[16]) {
    for (int i = 0; i < n_outl; i++)
        if (!memcmp(outl_w[i], w, 16 * sizeof(float))) return 1;
    return 0;
}

/* (r2-flicker, diagnostics) PS2_R2_SEQ_LOG=1: a frame's class runs (class:entries/native/kept) when it left parity unpaid
 * (and every 600th frame); 2: every frame */
static int seq_on = -1, seq_cls = -2, seq_n, seq_nat, seq_kept, seq_unpaid, seq_len;
static char seq_buf[2048];
static void seq_flush(void) {
    if (seq_cls != -2 && seq_len < (int)sizeof seq_buf - 40)
        seq_len += snprintf(seq_buf + seq_len, sizeof seq_buf - (size_t)seq_len, " %d:%d/%d/%d", seq_cls, seq_n, seq_nat, seq_kept);
    seq_cls = -2; seq_n = seq_nat = seq_kept = 0;
}
static void seq_entry(int cls) {
    if (seq_on < 0) { const char* se = getenv("PS2_R2_SEQ_LOG"); seq_on = se ? (atoi(se) > 1 ? 2 : 1) : 0; }
    if (!seq_on) return;
    if (cls != seq_cls) { seq_flush(); seq_cls = cls; }
    seq_n++;
}
static void seq_frame(void) {
    if (seq_on > 0) {
        seq_flush();
        if (seq_unpaid && seq_len) fprintf(stderr, "[r2] seq v%u unpaid %d:%s\n", ps2_vblank_count(), seq_unpaid, seq_buf);
        static uint32_t k;
        if (!seq_unpaid && seq_len && (seq_on == 2 || ++k % 600 == 0)) fprintf(stderr, "[r2] seq v%u ok:%s\n", ps2_vblank_count(), seq_buf);
    }
    seq_len = 0; seq_buf[0] = 0; seq_unpaid = 0;
}

/* (local-lights) the game's own lights: the static world (0x3DD490) keeps every registered LIGHT in a table of 256
 * pointers at +0x4154 (func 0x1A3D00 adds one, its slot index at LIGHT + 0x118); the light search (0x1A3F78) scores them
 * per object (LIGHT + 0x100 position, + 0x110 / + 0x114: score = a + b x distance) and copies the best 4 VU records (LIGHT
 * + 0x120, 3 qw) into the object's light set (notes/local-lights.md) */
#define SW_ADDR 0x003DD490u
#define SW_LIGHTS (SW_ADDR + 0x4154u)
static float ps2_rf(ps2_ctx* ctx, uint32_t a) { uint32_t u = ps2_r32(ctx, a); float f; memcpy(&f, &u, 4); return f; }
static void lights_dump(ps2_ctx* ctx) {
    static int on = -1;
    if (on < 0) { const char* e = getenv("PS2_REIM_LIGHTS_DUMP"); on = e && *e ? atoi(e) : 0; }
    if (!on || ps2_vblank_count() % 600u > 1u) return;
    int n = 0;
    for (uint32_t i = 0; i < 256; i++) {
        uint32_t L = ps2_r32(ctx, SW_LIGHTS + 4u * i);
        if (!L || L >= PS2_RAM_SIZE - 0x200u) continue;
        n++;
        float f[0x80 / 4];
        for (uint32_t k = 0; k < 0x80 / 4; k++) { uint32_t u = ps2_r32(ctx, L + 0xE0u + 4u * k); memcpy(&f[k], &u, 4); }
        uint32_t w[0x80 / 4];
        memcpy(w, f, sizeof w);
        fprintf(stderr, "[lights] v%u #%u L %06X idx %u kind %u (+E4 %08X) pos %.1f %.1f %.1f %.3g | sc %.4g %.4g %.4g %.4g | "
                "vu0 %08X %.4g %.4g %.4g | col %.4g %.4g %.4g %.4g | vu2 %.4g %.4g %.4g %.4g | +150 %.4g %.4g %.4g %.4g | +15C %08X +160 %08X +168 %.4g\n",
                ps2_vblank_count(), i, L, ps2_r32(ctx, L + 0x118u), w[0], w[1], f[8], f[9], f[10], f[11], f[12], f[13], f[14], f[15],
                w[16], f[17], f[18], f[19], f[20], f[21], f[22], f[23], f[24], f[25], f[26], f[27], f[28], f[29], f[30], f[31],
                ps2_r32(ctx, L + 0x15Cu), ps2_r32(ctx, L + 0x160u), ps2_rf(ctx, L + 0x168u));
        if (on >= 2 && n <= 3) {
            for (uint32_t k = 0; k < 0x180; k += 16)
                fprintf(stderr, "[lights]   +%03X %08X %08X %08X %08X\n", k, ps2_r32(ctx, L + k), ps2_r32(ctx, L + k + 4), ps2_r32(ctx, L + k + 8), ps2_r32(ctx, L + k + 12));
        }
    }
    fprintf(stderr, "[lights] v%u %d lights registered\n", ps2_vblank_count(), n);
}
/* the frame's point lights into its scene slot (Look = Reimagined only - Faithful / Retro never read them; PS2_REIMAGINE
 * wins as in gpu_light.h; PS2_REIM_LIGHTS=0: none) */
static uint32_t lights_capture(ps2_ctx* ctx, r2_light* out) {
    static int env_on = -2, env_reim = -2;
    if (env_on == -2) {
        const char* e = getenv("PS2_REIM_LIGHTS"); env_on = !(e && *e == '0');
        e = getenv("PS2_REIMAGINE"); env_reim = e && *e ? *e != '0' : -1;
    }
    int reim = env_reim >= 0 ? env_reim : settings_look(&ps2_settings) == SETTINGS_LOOK_REIMAGINED;
    if (!env_on || !reim) return 0;
    uint32_t n = 0;
    for (uint32_t i = 0; i < 256 && n < R2_SLOT_LIGHTS; i++) {
        uint32_t L = ps2_r32(ctx, SW_LIGHTS + 4u * i);
        if (!L || (L & 15u) || L >= PS2_RAM_SIZE - 0x200u || ps2_r32(ctx, L + 0x118u) != i) continue;
        uint32_t kind = ps2_r32(ctx, L + 0xE0u);
        if (kind != 1u) continue;                /* (point lights; 0: directional - the key light's business) */
        r2_light* o = &out[n];
        for (int k = 0; k < 3; k++) { o->pos[k] = ps2_rf(ctx, L + 0x100u + 4u * (uint32_t)k); o->col[k] = ps2_rf(ctx, L + 0x130u + 4u * (uint32_t)k); }
        o->r_out = ps2_rf(ctx, L + 0x168u);
        o->r_in = ps2_rf(ctx, L + 0x164u);
        o->amb = ps2_rf(ctx, L + 0x124u);
        o->dif = ps2_rf(ctx, L + 0x128u);
        o->cw = ps2_rf(ctx, L + 0x13Cu);
        o->id = i | ((L >> 4) << 8);
        o->kind = kind;
        o->flags = ps2_r32(ctx, L + 0x15Cu);
        o->pad[0] = o->pad[1] = 0;
        int ok = o->r_out > 1.0f && o->r_out < 1e5f;
        for (int k = 0; k < 3; k++) ok &= isfinite(o->pos[k]) && fabsf(o->pos[k]) < 1e6f && isfinite(o->col[k]);
        ok &= isfinite(o->amb) && isfinite(o->dif) && isfinite(o->r_in);
        if (!ok) continue;
        if (!(o->r_in >= 0.0f) || o->r_in > o->r_out) o->r_in = 0.0f;
        n++;
    }
    return n;
}

static void frame_begin(ps2_ctx* ctx) {
    lights_dump(ctx);
    seq_frame();
    fr_open = 1;
    fr_mode = mode_now();
    fr_block_sent = 0;
    fr_decode_ms = 0;
    prev_native = 0;
    memset(&VP, 0, sizeof VP);           /* (r2-flicker) nothing owed across frames */
    tail_owed = 0;
    parity_owed = 0;
    cpu_ab_frame();
    prev_class = -1;
    bracket_open = 0;
    epi_due = 0;
    part_open = 0;
    mark_2d = 0;
    st.frames++;
    if (fr_mode == R2_OFF) return;
    uint32_t wid = ps2_r32(ctx, WID_CURRENT);
    if (wid != cur_wid || !have_gen) { new_generation(wid); om_reset(); }
    fr_level_ok = levels_all;
    for (int i = 0; i < nlevels && !fr_level_ok; i++) fr_level_ok = levels[i] == wid;
    for (int i = 0; i < nblock && fr_level_ok; i++) fr_level_ok = block[i] != wid;
    uint32_t sp = ctx->r[29].uw[0];
    for (int i = 0; i < 4; i++) {
        uint32_t a = ps2_r32(ctx, sp + 0x8160 + 4 * (uint32_t)i), b = ps2_r32(ctx, sp + 0x8170 + 4 * (uint32_t)i);
        memcpy(&fr_block.c0[i], &a, 4);
        memcpy(&fr_block.c1[i], &b, 4);
    }
    for (int i = 0; i < 16; i++) {
        uint32_t a = ps2_r32(ctx, sp + 4 * (uint32_t)i);
        memcpy(&fr_block.clip[i], &a, 4);
    }
    r2_screen_model sm;
    fr_model_ok = r2_screen_model_of(&fr_block, &sm);
    {                                             /* (r2-m3) VU 10: *(sp + 0x8180) + 0x3E28 (f_00157FA0 at 0x1582A8) */
        uint32_t a = ps2_r32(ctx, sp + 0x8180) + 0x3E28u;
        for (int i = 0; i < 4; i++) { uint32_t u = ps2_r32(ctx, a + 4 * (uint32_t)i); memcpy(&fr_vu10[i], &u, 4); }
    }
    if (kinds_props) collect_outlines(ctx);
    fr_serial++;
    if (!fr_serial) fr_serial = 1;                /* (0 marks a slot being written) */
    fr_slot = NULL;
    if (fr_mode == R2_HYBRID) {
        if (!SL) SL = r2_slot_ring();
        if (SL) {
            fr_slot = &SL[fr_serial % R2_SLOTS];
            __atomic_store_n(&fr_slot->serial, 0u, __ATOMIC_RELEASE);
            __atomic_thread_fence(__ATOMIC_RELEASE);
            fr_slot->nent = fr_slot->nrun = fr_slot->nxq = 0;
            fr_slot->fb = fr_block;
            fr_slot->nlight = lights_capture(ctx, fr_slot->light);   /* (local-lights) */
        }
    }
}

static void frame_reset(void) {
    fr_open = 0;
    memset(alloc_mark, 0, sizeof alloc_mark);
}

/* (chars, diagnostics) PS2_CHARS_DUMP=<dir>[,<vblank>]: every decoded skinned mesh (m_<addr>.bin) and, at the given
 * VBlank's frame, every native outline entry's batches before skinning (o_<vblank>_<n>.bin) - notes/wip/chars.md */
static const char* chd_dir;
static uint32_t chd_vb, chd_on = 2, chd_n;
static FILE* chd_of;
static int chd_init(void) {
    if (chd_on == 2) {
        static char buf[260];
        const char* e = getenv("PS2_CHARS_DUMP");
        chd_on = e && *e;
        if (chd_on) {
            snprintf(buf, sizeof buf, "%s", e);
            char* c = strchr(buf, ',');
            if (c) { *c = 0; chd_vb = (uint32_t)atoi(c + 1); }
            chd_dir = buf;
        }
    }
    return (int)chd_on;
}
static void chd_mesh(uint32_t addr, const r2_mesh* m) {
    if (!chd_init() || !m->any_skin) return;
    char p[300];
    snprintf(p, sizeof p, "%s\\m_%08X.bin", chd_dir, addr);
    FILE* f = fopen(p, "wb");
    if (!f) return;
    fwrite(&m->nvtx, 4, 1, f); fwrite(m->vtx, sizeof(r2_vtx), m->nvtx, f);
    fwrite(&m->nidx, 4, 1, f); fwrite(m->idx, 4, m->nidx, f);
    fwrite(&m->nb, 4, 1, f);
    for (uint32_t b = 0; b < m->nb; b++) {
        const r2_batch* B = &m->b[b];
        uint32_t r[8] = { B->vfirst, B->vcount, B->ifirst, B->icount, B->skin | (uint32_t)B->lit << 8 | (uint32_t)B->cull << 16,
                          B->bone[0] | (uint32_t)B->bone[1] << 16, B->bone[2] | (uint32_t)B->bone[3] << 16, 0 };
        fwrite(r, 4, 8, f);
    }
    fclose(f);
}
static void chd_tap(uint32_t (*vu)[4], uint32_t X) {
    if (!chd_of) return;
    uint32_t p0 = vu[(X + 11) & 0x3FF][0] & 0xFFFF, p1 = vu[(X + 11) & 0x3FF][1] & 0xFFFF;
    uint32_t e0 = vu[(X + 11) & 0x3FF][2] & 0xFFFF, e1 = vu[(X + 11) & 0x3FF][3] & 0xFFFF;
    uint32_t hdr[8] = { X, p0, p1, e0, e1, vu[(X + 10) & 0x3FF][2] & 0xFFFF, 0, 0 };
    for (int b = 0; b < 4; b++) hdr[6 + b / 2] |= (vu[(X + 12) & 0x3FF][b] & 0xFFFF) << (16 * (b & 1));
    fwrite(hdr, 4, 8, chd_of);
    for (uint32_t p = p0; p != p1 && p < p0 + 0x400; p++) fwrite(vu[(X + p) & 0x3FF], 16, 1, chd_of);
    for (uint32_t e = e0; e != e1 && e < e0 + 0x400; e++) fwrite(vu[(X + e) & 0x3FF], 16, 1, chd_of);
    if (hdr[5]) for (uint32_t p = p0; p != p1 && p < p0 + 0x400; p++) fwrite(vu[(X + hdr[5] + (p - p0)) & 0x3FF], 16, 1, chd_of);
}
static void chd_outline_begin(uint32_t c2) {
    static uint32_t fvb;                 /* (the first frame at or after the VBlank) */
    uint32_t vb = ps2_vblank_count();
    if (!chd_init() || vb < chd_vb || (fvb && vb != fvb)) return;
    fvb = vb;
    char p[300];
    snprintf(p, sizeof p, "%s\\o_%u_%03u_%08X.bin", chd_dir, vb, chd_n++, c2);
    chd_of = fopen(p, "wb");
    r2_outline_tap = chd_of ? chd_tap : NULL;
}
static void chd_outline_end(void) {
    if (chd_of) fclose(chd_of);
    chd_of = NULL;
    r2_outline_tap = NULL;
}

/* (chars) smoother characters: an outline entry's lines follow the tessellated meshes' curves when this frame is drawn
 * with Look = Reimagined (PS2_REIMAGINE wins; the A phases of PS2_GPU_AB with R8 bits 64 / 1024 / 16384 are not) and the
 * quality is above Low (r2_tess_level; shaders/r2_tess.hlsl's parameters: gpu_exec_mft.h mft_tess) */
static void curve_set(void) {
    static int env_reim = -2, ab_r8;
    static float alpha, tolk;
    if (env_reim == -2) {
        const char* e = getenv("PS2_REIMAGINE"); env_reim = e && *e ? *e != '0' : -1;
        e = getenv("PS2_GPU_AB_R8"); ab_r8 = e && *e && getenv("PS2_GPU_AB") ? (int)strtol(e, NULL, 0) : 0;
        e = getenv("PS2_REIM_TESS_A"); alpha = e && *e ? (float)atof(e) : 0.6f;
        e = getenv("PS2_REIM_TESS_TOL"); tolk = e && *e ? (float)atof(e) : 1.0f;
    }
    int reim = env_reim >= 0 ? env_reim : settings_look(&ps2_settings) == SETTINGS_LOOK_REIMAGINED;
    int lv = reim ? r2_tess_level() : 0;
    if (gpu_ab_phase == 0 && (ab_r8 & (64 | 1024 | 16384))) lv = 0;
    r2_curve.on = lv > 0 && alpha > 0.0f;
    r2_curve.alpha = alpha;
    r2_curve.tol = (lv >= 3 ? 0.09f : lv == 2 ? 0.12f : 0.18f) * tolk;   /* (GS pixels: ~0.35 .. 0.75 pixels at 1440p) */
    r2_curve.kmax = lv >= 3 ? 5 : lv == 2 ? 4 : 3;
}

static uint32_t fail_bytes;               /* (r2-m5, census) the bytes of the chain mesh_for failed on last */
/* the mesh of a DMA chain: cached per generation, decoded under the frame's budget; handle or 0 (*reason set) */
static uint32_t mesh_for(uint32_t addr, int form, int* reason) {
    mesh_map* s = MM;
    if (!s || !addr || (addr & 0x80000000u) || addr + 64 > PS2_RAM_SIZE) { *reason = R2M_TAG; return 0; }
    const uint8_t* head = ps2_ram + (addr & 0x1FFFFF0u);
    uint32_t h = (addr * 2654435761u) >> 17;
    for (uint32_t n = 0; n < HASH_N; n++, h = (h + 1) & (HASH_N - 1)) {
        if (!s->hk[h]) break;
        if (s->hk[h] == addr && s->hform[h] == form) {
            if (memcmp(s->fp[h], head, 32)) { s->hk[h] = 0xFFFFFFFFu; break; }   /* (content changed: removed) */
            if (s->hv[h] & 0x80000000u) {
                /* (r2-m5) a chain that failed to decode (perhaps before its final content): re-hashed every 2 s, decoded again
                 * when it changed */
                uint32_t vb = ps2_vblank_count();
                fail_bytes = s->hby[h];
                if (vb - s->hvb[h] < 120u) { *reason = (int)(s->hv[h] & 0xFF); return 0; }
                s->hvb[h] = vb;
                if (r2_mesh_hash(ps2_ram, addr) == s->hfh[h]) { *reason = (int)(s->hv[h] & 0xFF); return 0; }
                s->hk[h] = 0xFFFFFFFFu;
                st.stale++;
                break;
            }
            const r2_mesh* cm = r2_mesh_get(s->hv[h]);
            if (!cm) { s->hk[h] = 0xFFFFFFFFu; break; }
            /* (r2-m5) the whole chain as decoded? The game rewrites mesh DMA in place while a level streams in (ep1 hub:
             * ~45 chains per run decoded before their final content with the first 32 bytes already final; the stale
             * decode drew a tree as another mesh's shards). */
            if (!r2_src_same(cm->src, ps2_ram)) {
                st.stale++;
                if (verify_on)
                    fprintf(stderr, "[r2] stale mesh v%u: %08X form %d (decoded %016llX, now %016llX)\n", ps2_vblank_count(),
                            addr, form, (unsigned long long)cm->hash, (unsigned long long)r2_mesh_hash(ps2_ram, addr));
                s->hk[h] = 0xFFFFFFFFu;
                break;
            }
            return s->hv[h];
        }
    }
    if (fr_decode_ms > budget_ms) { *reason = -1; return 0; }
    double t0 = now_ms();
    r2_mesh* m = NULL;
    int r = r2_mesh_decode(ps2_ram, addr, form, &m);
    uint32_t handle = 0;
    if (!r && !(handle = r2_store_add(m))) { r2_mesh_free(m); m = NULL; r = R2M_SIZE; }
    double dt = now_ms() - t0;
    fr_decode_ms += dt;
    st.decode_ms += dt;
    for (h = (addr * 2654435761u) >> 17; s->hk[h] && s->hk[h] != 0xFFFFFFFFu; h = (h + 1) & (HASH_N - 1)) {}
    s->hk[h] = addr;
    s->hform[h] = (uint8_t)form;
    memcpy(s->fp[h], head, 32);
    if (r) {
        s->hv[h] = 0x80000000u | (uint32_t)r;
        s->hfh[h] = r2_mesh_hash(ps2_ram, addr);
        s->hby[h] = r2_hash_bytes;
        fail_bytes = r2_hash_bytes;
        s->hvb[h] = ps2_vblank_count();
        st.decode_fail++;
        st.reason[r]++;
        *reason = r;
        return 0;
    }
    s->hv[h] = handle;
    st.decoded++;
    if (chd_on) chd_mesh(addr, m);
    return handle;
}

/* would the entry be a native candidate (class, form, cached decode)? (decides whether a native entry carries the
 * state epilogue: the next one is exact) */
static int likely_native(ps2_ctx* ctx, uint32_t e) {
    if (e < RENDER_LIST || e >= RENDER_LIST + RENDER_LIST_MAX * 16) return 0;
    int prop = alloc_mark[(e - RENDER_LIST) / 16u];
    uint32_t prio = ps2_r32(ctx, e);
    if (prio > 25 || !MAINCLASS(ps2_r32(ctx, CLASS_TABLE + prio * 4))) return 0;
    uint32_t c1 = ps2_r32(ctx, e + 8), c2 = ps2_r32(ctx, e + 12);
    if (!c1 || !MM || (prop ? !kinds_props || !c2 : !kinds_world)) return 0;
    uint32_t addr = c2 ? c2 : c1;
    uint32_t h = (addr * 2654435761u) >> 17;
    for (uint32_t n = 0; n < HASH_N && MM->hk[h]; n++, h = (h + 1) & (HASH_N - 1))
        if (MM->hk[h] == addr) return !(MM->hv[h] & 0x80000000u);
    return 1;                            /* not seen yet: probably (a wrong guess only moves the epilogue) */
}

/* Is the mesh inside the VU's clipping volume (|x|, |y|, |z| <= w: its guard band)? A triangle crossing it is clipped by
 * the VU program's own clipper (0x2540: the clipped fans' new vertices in its arithmetic), whose Z a GPU's clipping does
 * not reproduce to the unit - the depth ties of later exact draws (shadow volumes on the ground) need it. Such meshes
 * (near the camera) stay exact: the 8 corners of the mesh's bounds in clip space. */
static int inside_guard(const r2_mesh* m, const float mc[16]) {
    for (int k = 0; k < 8; k++) {
        float x = k & 1 ? m->bmax[0] : m->bmin[0], y = k & 2 ? m->bmax[1] : m->bmin[1], z = k & 4 ? m->bmax[2] : m->bmin[2];
        float c[4];
        for (int j = 0; j < 4; j++) c[j] = x * mc[j] + y * mc[4 + j] + z * mc[8 + j] + mc[12 + j];
        float lim = c[3] * 0.999f;
        if (!(c[3] > 0.0f) || c[0] > lim || c[0] < -lim || c[1] > lim || c[1] < -lim || c[2] > lim || c[2] < -lim) return 0;
    }
    return 1;
}

/* (r2-m5) A mesh whose bounds cross the guard band may still need no clipping: when every triangle lies inside the
 * VU's clipping volume or wholly outside one of its planes, the VU's clipper draws nothing for it, and the clip pipeline
 * (r2.hlsl r2_gs_clip: the same CLIPW outcodes on the VU-exact clip coordinates) reproduces it exactly. Decided here in
 * float with a margin far above the VU's rounding (round toward zero: a few ulps of the terms); a triangle near a plane
 * counts as crossing (the entry stays exact). Rigid meshes; a few ns a vertex. PS2_R2_GCLEAN=0: off. */
static uint8_t gb_o[4096];
static int guard_clean(const r2_mesh* m, const float M[16]) {
    if (m->nvtx > 4096) return 0;
    for (uint32_t i = 0; i < m->nvtx; i++) {
        const r2_vtx* v = &m->vtx[i];
        float e[4], c[4];
        for (int j = 0; j < 4; j++) {
            float a = v->x * M[j], b = v->y * M[4 + j], d = v->z * M[8 + j];
            c[j] = a + b + d + M[12 + j];
            e[j] = (fabsf(a) + fabsf(b) + fabsf(d) + fabsf(M[12 + j])) * 2e-6f + 1e-30f;
        }
        uint32_t o = 0;                  /* bits 0..5: surely outside a plane; bit 7: not surely inside */
        float w = c[3];
        for (int j = 0; j < 3; j++) {
            float t = e[j] + e[3];
            if (c[j] - t > w) o |= 1u << (2 * j);
            if (-c[j] - t > w) o |= 2u << (2 * j);
            if (!(c[j] + t <= w && -c[j] + t <= w)) o |= 0x80;
        }
        if (!(w - e[3] > 0.0f)) o |= 0x80;
        gb_o[i] = (uint8_t)o;
    }
    for (uint32_t t = 0; t + 2 < m->nidx; t += 3) {
        uint32_t a = gb_o[m->idx[t]], b = gb_o[m->idx[t + 1]], c = gb_o[m->idx[t + 2]];
        if (!((a | b | c) & 0x80)) continue;                 /* all inside */
        if (a & b & c & 0x3F) continue;                      /* all outside one plane */
        return 0;
    }
    return 1;
}

/* ---- (r2-m3) lit / skinned entries: the extra qwords (light block + the header's qwords R2_HQ_LO .. hq_hi: bones, UV
 * offsets), from the header just parsed (r2_header_qw) ---------------------------------------------------------- */
static float xbuf[R2_LIGHT_QW + R2_HQ_MAX][4];
static int lit_extra(const r2_mesh* m) {
    if (m->any_lit) {
        if (!r2_lights_prep(r2_header_qw, m, fr_vu10, (float(*)[4])xbuf)) return -1;
    } else memset(xbuf, 0, R2_LIGHT_QW * 16);
    uint32_t hi = m->hq_hi > R2_HQ_LO ? m->hq_hi : R2_HQ_LO;
    for (uint32_t q = R2_HQ_LO; q < hi; q++) {
        const uint32_t* v = r2_header_qw(q);
        if (v) memcpy(xbuf[R2_LIGHT_QW + q - R2_HQ_LO], v, 16);
        else memset(xbuf[R2_LIGHT_QW + q - R2_HQ_LO], 0, 16);
    }
    for (uint32_t b = 0; b < m->nb; b++) {
        const r2_batch* B = &m->b[b];
        if (B->skin)
            for (int j = 0; j < 4; j++)
                for (uint32_t r = 0; r < 4; r++) if (!r2_header_qw(B->bone[j] + r)) return -2;   /* (a bone not uploaded) */
        if (B->tanim) {
            const uint32_t* t = r2_header_qw(B->tanim);
            if (!t || (t[2] & 0xFFFF)) return -3;            /* (a TEX0 swap this frame: exact) */
        }
    }
    return (int)(R2_LIGHT_QW + (hi - R2_HQ_LO));
}

static int corner_inside(float x, float y, float z, const float* B, const float mc[16]) {
    float p[3] = { x, y, z };
    if (B) for (int j = 0; j < 3; j++) p[j] = x * B[j] + y * B[4 + j] + z * B[8 + j] + B[12 + j];
    float c[4];
    for (int j = 0; j < 4; j++) c[j] = p[0] * mc[j] + p[1] * mc[4 + j] + p[2] * mc[8 + j] + mc[12 + j];
    float lim = c[3] * 0.999f;
    return c[3] > 0.0f && c[0] <= lim && c[0] >= -lim && c[1] <= lim && c[1] >= -lim && c[2] <= lim && c[2] >= -lim;
}
/* a skinned mesh's vertices are convex combinations of its rest positions under its bones: inside the union of the
 * rest bounds' images under every bone it uses */
static int skin_inside_guard(const r2_mesh* m, const float mc[16]) {
    static uint32_t seen[R2_HQ_MAX], seen_gen;
    seen_gen++;
    int rigid = 0;
    for (uint32_t b = 0; b < m->nb; b++) {
        const r2_batch* B = &m->b[b];
        if (!B->skin) { rigid = 1; continue; }
        for (int j = 0; j < 4; j++) {
            uint32_t o = B->bone[j];
            if (seen[o] == seen_gen) continue;
            seen[o] = seen_gen;
            const float* M = xbuf[R2_LIGHT_QW + o - R2_HQ_LO];
            for (int k = 0; k < 8; k++)
                if (!corner_inside(k & 1 ? m->bmax[0] : m->bmin[0], k & 2 ? m->bmax[1] : m->bmin[1], k & 4 ? m->bmax[2] : m->bmin[2], M, mc))
                    return 0;
        }
    }
    if (rigid)
        for (int k = 0; k < 8; k++)
            if (!corner_inside(k & 1 ? m->bmax[0] : m->bmin[0], k & 2 ? m->bmax[1] : m->bmin[1], k & 4 ? m->bmax[2] : m->bmin[2], NULL, mc))
                return 0;
    return 1;
}

/* (stray-tri, diagnostics) PS2_R2_STRAY=1: every native entry's triangles that R2 draws without a clip stage (plain
 * pipeline: all of an inside entry's, a run table's) with each vertex as the GPU computes it (skinned: r2_lit_eval with
 * the entry's bones); a vertex outside the VU's guard band (w <= 0, |x|, |y|, |z| > w) on such a triangle is drawn at a
 * wrapped / mirrored GS position - a one-frame spike. Logged ("[stray]", up to 400 lines) with the entry and path. */
static int stray_on = -1;
static uint8_t stray_o[R2_CLIP_VMAX];
static void stray_check(const r2_mesh* m, const float M[16], uint32_t eflags, int xn, uint32_t c1, uint32_t c2, int form,
                        int cls, uint32_t idx, const uint32_t* rt0) {
    if (stray_on < 0) { const char* e = getenv("PS2_R2_STRAY"); stray_on = e && atoi(e) > 0; }
    if (!stray_on || !m || m->nvtx > R2_CLIP_VMAX) return;
    if ((eflags & R2E_CLIP) && !(eflags & R2E_RUNS)) return;     /* (the clip stage draws only triangles inside) */
    static int lines;
    static uint32_t ents, tris, bad;
    ents++;
    const float (*hq)[4] = (const float (*)[4])xbuf[R2_LIGHT_QW];
    float cc4[4];
    for (uint32_t b = 0; b < m->nb; b++) {
        const r2_batch* B = &m->b[b];
        for (uint32_t i = B->vfirst; i < B->vfirst + B->vcount && i < m->nvtx; i++) {
            const r2_vtx* v = &m->vtx[i];
            float p[3] = { v->x, v->y, v->z };
            if (B->skin && xn) { uint32_t col[2]; r2_lit_eval(v, B, (const float (*)[4])xbuf, hq, p, col); }
            for (int j = 0; j < 4; j++) cc4[j] = p[0] * M[j] + p[1] * M[4 + j] + p[2] * M[8 + j] + M[12 + j];
            uint8_t o = 0;
            if (!(cc4[3] > 0.0f)) o |= 64;
            for (int j = 0; j < 3; j++) { if (cc4[j] > cc4[3]) o |= (uint8_t)(1u << (2 * j)); if (cc4[j] < -cc4[3]) o |= (uint8_t)(2u << (2 * j)); }
            stray_o[i] = o;
        }
    }
    const uint32_t* rt = (eflags & R2E_RUNS) && rt0 ? rt0 + 2 : NULL;
    for (uint32_t b = 0; b < m->nb; b++) {
        const r2_batch* B = &m->b[b];
        uint32_t nr = rt ? *rt++ : 1;
        for (uint32_t q = 0; q < nr; q++) {
            uint32_t t0 = rt ? rt[q] & 0xFFFF : 0, tn = rt ? rt[q] >> 16 : B->icount / 3;
            for (uint32_t t = t0; t < t0 + tn && 3 * t + 2 < B->icount; t++) {
                const uint32_t* ix = m->idx + B->ifirst + 3 * t;
                tris++;
                uint32_t a = stray_o[ix[0]], bb = stray_o[ix[1]], c = stray_o[ix[2]];
                if (!(a | bb | c)) continue;
                bad++;
                if (lines < 400) {
                    lines++;
                    fprintf(stderr, "[stray] v%u cls %d ent %u %s %08X/%08X mesh %08X nb %u path %s%s skin %u lit %u batch %u tri %u oc %02X %02X %02X"
                            " (%u bad of %u tris, %u entries)\n", ps2_vblank_count(), cls, idx, form ? "form1" : "form0", c1, c2,
                            m->handle, m->nb, rt ? "runs" : "inside", (eflags & R2E_FANS) ? "+fans" : "", B->skin, B->lit, b, t,
                            a, bb, c, bad, tris, ents);
                }
            }
        }
        if (rt) rt += nr;
    }
}

/* (r2-m5b) a mesh crossing the guard band (r2_clip.c): the run table of the triangles the VU draws as strips into
 * fan_rt, the clipper's packets for the ones it clips into fan_buf */
static uint8_t fan_buf[1u << 18];
static r2_fanbuf fan_o;
static uint32_t fan_last;
static uint32_t fan_rt[8192];
static int clip_fans(const r2_mesh* m, const float M[16], float fade) {
    double t0 = stats_on ? now_ms() : 0;
    fan_o = (r2_fanbuf){ fan_buf, 0, sizeof fan_buf, 0, 0, 0, 0 };
    int ok = r2_clip_entry(m, M, fade, &fr_block, &fan_o, &fan_last, fan_rt, 8192);
    if (!ok) st.fan_no[r2_clip_why < 7 ? r2_clip_why : 0]++;
    if (stats_on) st.fan_ms += now_ms() - t0;
    return ok;
}

static void close_bracket(ps2_ctx* ctx, int cls) {
    if (!bracket_open) return;
    bracket_open = 0;
    adlist l = { .n = 0 };
    ad_hint(&l, R2H_END, 0, 0);
    /* the entry's own tail kicks first (the main program's continuations), unless a class switch did it */
    int same = MAINCLASS(cls) && MAINCLASS(prev_class);
    dmas_put(ctx, same ? MSCAL(0x3AB0) : 0, same ? MSCAL(0x0000) : 0, l.p, l.n);
}

/* (r2-flicker) VIF1 as the dropped chains of native meshes leave it. Its registers persist across chains and the game's
 * later exact chains rely on them: the shadow-volume class (188054619) unpacks its vertex flags with a masked UNPACK
 * under the STMASK 3F3F3F3F the world's chains leave (only W written, XYZ kept); with the mask a character chain left
 * (50505050) its volumes came out wrong and Sly's lamp shadow vanished on native floors. And each MSCAL flips VIF1's
 * double buffer: an all-exact frame reaches the shadow class with the same parity every frame. Native meshes owe both:
 * the registers their chains write (decoder-tracked: STCYCL / STMOD / STMASK / STROW / STCOL, the last chain's values)
 * and their MSCAL count mod 2 (an MSCAL 0x0000: the main program's [E] NOP), put before the next exact chain - while the
 * main program is still resident and before a render class switch's own packets (ok: at the native entry's hook, or the
 * next entry is of the same class); otherwise the owed state is dropped (it would land after the switch's packets).
 * PS2_R2_VIFSTATE=0: off (diagnostics). */
static void owe_vif(const r2_mesh* m) {
    if (m->vif_set & R2_VIF_OFST) VP.flips = m->flips & 1u;   /* (its OFFSET set DBF 0: the parity from there) */
    else VP.flips ^= m->flips & 1u;
    if (m->vif_set & R2_VIF_BASE) VP.base = m->vif_base;
    if (m->vif_set & R2_VIF_OFST) VP.ofst = m->vif_ofst;
    if (m->vif_set & R2_VIF_CYCLE) VP.cycle = m->vif_cycle;
    if (m->vif_set & R2_VIF_MODE) VP.mode = m->vif_mode;
    if (m->vif_set & R2_VIF_MASK) VP.mask = m->vif_mask;
    if (m->vif_set & R2_VIF_ROW) memcpy(VP.row, m->vif_row, 16);
    if (m->vif_set & R2_VIF_COL) memcpy(VP.col, m->vif_col, 16);
    VP.set |= m->vif_set;
}
static void flush_vif(ps2_ctx* ctx, int ok) {
    static int env = -1;
    if (env < 0) { const char* e = getenv("PS2_R2_VIFSTATE"); env = e ? (int)strtol(e, NULL, 0) : 0xFE; }   /* (flips off by default: unsafe, see notes)   /* (bits: 1 flips, 2 cycle, 4 mode, 8 mask, 16 row, 32 col, 64 base, 128 offset) */
    VP.set &= (uint32_t)env >> 1;
    if (!(env & 1)) VP.flips = 0;
    /* the flips: now only before a class switch (ok 2, the main program still resident: MSCAL 0x0000 is its [E] NOP);
     * within the class the main program goes on and its next chain reads the "other" buffer the last exact chain filled
     * (the parity as if the native chains were not there), so they stay owed - for the shadow class (owe_flips_class) */
    uint32_t fl = ok == 2 ? VP.flips : 0;
    if (!env || !ok || (!VP.set && !fl)) { uint32_t keep = VP.flips; memset(&VP, 0, sizeof VP); VP.flips = keep; return; }
    uint32_t w[24], n = 0;
    if (VP.set & R2_VIF_BASE) w[n++] = 0x03000000u | (VP.base & 0x3FF);
    if (VP.set & R2_VIF_OFST) w[n++] = 0x02000000u | (VP.ofst & 0x3FF);   /* (DBF 0, TOPS = BASE) */
    if (fl) w[n++] = MSCAL(0x0000);
    if (VP.set & R2_VIF_CYCLE) w[n++] = 0x01000000u | (VP.cycle & 0xFFFF);
    if (VP.set & R2_VIF_MODE) w[n++] = 0x05000000u | (VP.mode & 3);
    if (VP.set & R2_VIF_MASK) { w[n++] = 0x20000000u; w[n++] = VP.mask; }
    if (VP.set & R2_VIF_ROW) { w[n++] = 0x30000000u; memcpy(w + n, VP.row, 16); n += 4; }
    if (VP.set & R2_VIF_COL) { w[n++] = 0x31000000u; memcpy(w + n, VP.col, 16); n += 4; }
    if (dmas_vif(ctx, w, n)) { uint32_t keep = fl ? 0 : VP.flips; st.vif_owed++; memset(&VP, 0, sizeof VP); VP.flips = keep; }   /* (else: retried) */
}

/* flips still owed are paid at the first entry of the next render class (after its switch packets): class 0 <-> 11 run the
 * main program (0x0000: [E] NOP), the shadow-volume classes 6 / 7 program 188054619 (0x1A90: [E] NOP before a NOP). From
 * a class switch on the game's chains read VU data across classes by VIF1's double-buffer parity (the shadow volumes:
 * the caster's data its class-11 chain left), which must be an all-exact frame's */
static void owe_flips_class(ps2_ctx* ctx, int cls) {
    if (!VP.flips || prev_class < 0 || cls == prev_class) return;
    uint32_t w;
    if (MAINCLASS(cls)) w = MSCAL(0x0000);   /* (class 0 / 11: the main program, its [E] NOP) */
    else return;                         /* (another program: its [E] NOP is not known for every level - the flips stay owed) */
    if (dmas_vif(ctx, &w, 1)) VP.flips = 0;
}

static int cpu_ab = -1;                  /* PS2_GPU_AB_EE=3: kept chains in B phases only (CPU A/B, cpu_ab_frame) */
static int keep_chains(void) {
    static int keep = -1;
    if (keep < 0) { const char* v = getenv("PS2_R2_KEEPCHAIN"); keep = !(v && *v == '0'); }
    if (cpu_ab < 0) { const char* v = getenv("PS2_GPU_AB_EE"); cpu_ab = v && *v == '3'; }
    static int vab = -1;                 /* (stray-tri, diagnostics) PS2_R2_KEEPCHAIN_AB=n: kept chains only in VBlanks with (v / n) odd */
    if (vab < 0) { const char* v = getenv("PS2_R2_KEEPCHAIN_AB"); vab = v ? atoi(v) : 0; }
    if (vab > 0 && !((ps2_vblank_count() / (uint32_t)vab) & 1)) return 0;
    return keep && (!cpu_ab || gpu_ab_phase != 0);
}
/* (r2-flicker) the CPU A/B report: game frame time, VU1 and VIF1 ms per frame per phase (vu.c / vif.c timers) */
extern volatile int vu_ab_phase;
extern double vu_ab_ms[2][2];
double vu_ab_now(void);
static void cpu_ab_frame(void) {
    if (cpu_ab <= 0) return;
    static double last, fr_ms[2], vu0[2][2];
    static uint32_t n[2], tot, skip;
    static int lastp = -2;
    double now = vu_ab_now();
    int p = gpu_ab_phase > 0;
    if (p != lastp) { skip = 16; lastp = p; }   /* (a phase's first frames: work of the other phase still in flight) */
    if (skip) { skip--; vu_ab_phase = -1; last = now; return; }
    if (vu_ab_phase == p && last > 0) { fr_ms[p] += now - last; n[p]++; }
    else { vu0[p][0] = vu_ab_ms[p][0]; vu0[p][1] = vu_ab_ms[p][1]; }
    vu_ab_phase = p;
    last = now;
    if (++tot % 1200 == 0 && n[0] && n[1])
        fprintf(stderr, "[r2] cpu-ab A (chains dropped): %u frames, %.3f ms per frame, VU1 %.3f, VIF1 %.3f | B (kept): %u frames, %.3f, VU1 %.3f, VIF1 %.3f\n",
                n[0], fr_ms[0] / n[0], vu_ab_ms[0][0] / n[0], vu_ab_ms[0][1] / n[0], n[1], fr_ms[1] / n[1], vu_ab_ms[1][0] / n[1], vu_ab_ms[1][1] / n[1]);
    (void)vu0;
}
/* after a kept chain: its last packet, pending in the VU, flushed with the kicks dropped (MSCAL 0x3AB0, the main program's
 * class-end flush, then 0x0000 to keep the double-buffer parity), at the next entry's hook of the same class */
static void drop_tail(ps2_ctx* ctx) {
    if (!tail_owed) return;
    uint32_t w[4] = { 0x07000000u | 0xA5A5u, 0x07000000u | 2u, MSCAL(0x3AB0), MSCAL(0x0000) };
    if (dmas_vif(ctx, w, 4)) tail_owed = 0;
}

/* (r2-flicker) a native entry's mesh chain: kept, with VIF1 told to skip its programs (MARK 0xA5A5, MARK n: its n MSCALs
 * flip the double buffer but run nothing, vif.c) - so its uploads reach VU memory and VIF1's registers and buffer parity
 * are an all-exact frame's: later exact chains read them (the main program's "other" buffer, the shadow-volume class's
 * masked unpacks under the world's STMASK and its cross-class reads by the parity). Written last before the entry's
 * CALLs: nothing with an MSCAL may come between. Else (PS2_R2_KEEPCHAIN=0, or no room) the CALL is zeroed as before and
 * the VIF registers are owed (owe_vif). */
/* the entries left in this render class before the next class switch, and whether the next class runs another VU1
 * program (the shadow-volume classes): cached per class run (the render list's pointer array, r21 / r20) */
/* (r2-flicker) the previous decision per entry (its header / static packet and mesh DMA: one object, every frame):
 * native or exact, for before_foreign's prediction of later runs. Not recorded: an entry made exact only because it was
 * the last before a class switch (exact_last: structural, not the object's) */
#define NAT_CAP 8192u
static struct { uint64_t key; uint8_t nat; } nat_tab[NAT_CAP];
static uint32_t nat_hash(uint64_t key) { return (uint32_t)((key * 0x9E3779B97F4A7C15ull) >> 51) & (NAT_CAP - 1); }
static void nat_note(uint32_t c1, uint32_t c2, int nat) {
    uint64_t key = (uint64_t)c1 << 32 | c2;
    uint32_t h = nat_hash(key);
    for (uint32_t i = 0; i < 16; i++, h = (h + 1) & (NAT_CAP - 1))
        if (!nat_tab[h].key || nat_tab[h].key == key) { nat_tab[h].key = key; nat_tab[h].nat = (uint8_t)(nat ? 1 : 2); return; }
    nat_tab[nat_hash(key)].key = key; nat_tab[nat_hash(key)].nat = (uint8_t)(nat ? 1 : 2);   /* (full: overwrite) */
}
static int nat_guess(ps2_ctx* ctx, uint32_t e) {
    uint32_t c1 = ps2_r32(ctx, e + 8), c2 = ps2_r32(ctx, e + 12);
    uint64_t key = (uint64_t)c1 << 32 | c2;
    uint32_t h = nat_hash(key);
    for (uint32_t i = 0; i < 16 && nat_tab[h].key; i++, h = (h + 1) & (NAT_CAP - 1))
        if (nat_tab[h].key == key) return nat_tab[h].nat == 1;
    return 0;                                    /* (not seen yet: exact - a wrong guess costs a kept run, no shadow) */
}

static int before_foreign(ps2_ctx* ctx, int cls, uint32_t* dist) {
    static uint32_t sw_ptr, sw_serial;
    static int sw_foreign, look = -1;
    /* main-class runs between this run and the foreign class that will have no native entry are looked through (the
     * previous frame's decisions, nat_guess; a run's last entry is exact anyway): exact class-11 entries (Sly near a lamp,
     * 1 - 2 entries; a boss, 18) between the world's last class-0 run and the shadow volumes cannot pay the parity the
     * dropped class-0 chains owe, so this run keeps its chains then. A run with native entries keeps its own (the same
     * rule: its next class is the foreign one), but runs of up to 16 entries are looked through either way.
     * PS2_R2_LOOKTHROUGH=0: the next run only (as 478f6ad) */
    if (look < 0) { const char* e = getenv("PS2_R2_LOOKTHROUGH"); look = !(e && *e == '0'); }
    uint32_t cur = ctx->r[21].uw[0], left = ctx->r[20].uw[0];
    if (sw_serial != fr_serial || cur >= sw_ptr) {
        sw_serial = fr_serial;
        sw_ptr = cur + 4u * left;
        sw_foreign = 0;
        int scls = cls, first = 1, pend = 0, nat = 0;
        uint32_t len = 0;
        for (uint32_t j = 1; j < left; j++) {
            uint32_t nx = ps2_r32(ctx, cur + 4u * j), np = nx ? ps2_r32(ctx, nx) : 0xFFFFFFFFu;
            int nc = np <= 25 ? (int)ps2_r32(ctx, CLASS_TABLE + np * 4) : -1;
            if (nc == scls) {
                if (!first) {
                    nat |= pend;                 /* (the entry before this one is not its run's last) */
                    pend = nat_guess(ctx, nx);
                    /* a later run with native entries keeps its own; looked through anyway while short (16 entries):
                     * a wrong guess then costs a kept run, not a wrong shadow */
                    if (++len > 16 && nat) break;
                }
                continue;
            }
            if (first) { sw_ptr = cur + 4u * j; first = 0; }
            if (nc < 0) break;
            if (!MAINCLASS(nc)) { sw_foreign = 1; break; }
            if (!look) break;
            scls = nc;
            pend = nat_guess(ctx, nx);
            nat = 0;
            len = 1;
        }
    }
    *dist = (sw_ptr - cur) / 4u;
    return sw_foreign;
}

/* a kept chain's programs: run (their packets dropped) only where the next class's program reads what they leave in VU
 * memory - the class run just before a class of another program (the shadow volumes read the main program's output
 * buffers there); elsewhere only the uploads, VIF registers and buffer flips (PS2_R2_RUNPROG=0 never, 1 always, 2 that,
 * the default; PS2_R2_RUNPROG_K=n: only the last n entries before that switch) */
static int run_programs(ps2_ctx* ctx, int cls) {
    static int mode = -1, k;
    if (mode < 0) { const char* e = getenv("PS2_R2_RUNPROG"); mode = e ? atoi(e) : 2; e = getenv("PS2_R2_RUNPROG_K"); k = e ? atoi(e) : 0; }
    if (mode != 2) return mode == 1;
    uint32_t dist;
    return before_foreign(ctx, cls, &dist) && (!k || dist <= (uint32_t)k);
}

/* The chains: elsewhere a native entry's chain is dropped as before (its uploads, programs and packets: the main program's
 * next exact chain reads the "other" buffer the last executed chain filled, so the double-buffer parity stays as if the
 * dropped chains were absent; R2's CPU win). Only its VIF registers are owed (owe_vif: the next chain may rely on them) and
 * its MSCALs counted (parity_owed). In the class run just before a class of another program (run_programs: the shadow
 * volumes, which read the main program's output buffers and data across classes by the parity) the chains are kept and
 * their programs run with their packets dropped, and before the first of them the owed flips are paid - flips only, no
 * program (MARK 0xA5A6: vif.c), and harmless there: that kept chain's own packets are dropped and its uploads exact. So
 * the foreign class meets the VU memory, VIF registers and parity of an all-exact frame. PS2_R2_KEEPCHAIN=0: drop all. */
static void drop_chain(ps2_ctx* ctx, const r2_mesh* m, uint32_t e, int form, int cls) {
    if (keep_chains() && m->nmscal < 0x10000u && run_programs(ctx, cls)) {
        uint32_t w[5], n = 0;
        if (parity_owed) { w[n++] = 0x07000000u | 0xA5A6u; w[n++] = 0x07000000u | 1u; w[n++] = MSCAL(0x0000); }
        w[n++] = 0x07000000u | 0xA5A5u;
        w[n++] = 0x07000000u | m->nmscal;
        if (dmas_vif(ctx, w, n)) {
            parity_owed = 0;
            memset(&VP, 0, sizeof VP);           /* (the kept chain sets its own registers) */
            st.chains_run++; seq_kept++;
            tail_owed = 1;
            return;
        }
    }
    owe_vif(m);
    parity_owed ^= m->nmscal & 1u;
    if (form) ps2_w32(ctx, e + 12, 0);           /* the mesh DMA; the header packet at +8 stays */
    else ps2_w32(ctx, e + 8, 0);                 /* the whole static packet */
}

/* the entry after the current one (of render class cls) is of another render class: the class switch's packets (end /
 * begin functions, another program's MPG) come between them */
static int next_switches(ps2_ctx* ctx, int cls) {
    uint32_t next = ctx->r[20].uw[0] > 1 ? ps2_r32(ctx, ctx->r[21].uw[0] + 4) : 0;
    uint32_t np = next ? ps2_r32(ctx, next) : 0xFFFFFFFFu;
    return next && np <= 25 && (int)ps2_r32(ctx, CLASS_TABLE + np * 4) != cls;
}

static void owe_epilogue(ps2_ctx* ctx, int vif_ok) {
    flush_vif(ctx, vif_ok);
    if (!epi_due) return;
    adlist l = { .n = 0 };
    ad_epilogue(&l, &epi_pass);
    if (dmas_put(ctx, 0, 0, l.p, l.n)) { st.epilogues++; epi_due = 0; }   /* (else: retried before the next exact entry) */
}

/* (r2-m8, R8) motion vectors: each native entry's world x clip of the previous frame, found by the entry's identity (its
 * header / static packet address and mesh DMA: one object, every frame). An open-addressing table tagged with the frame
 * serial; an object seen for the first time (or not in the last frame) gets its own matrix (no motion). PS2_R2_MV=0: off
 * (every prev = the current matrix: no EE cost) */
#define MV_CAP 16384u
typedef struct { uint64_t key; uint32_t frame; float m[16], mp[16]; } mv_ent;
static mv_ent* mv_tab;
static int mv_on = -1;
static void mv_prev(uint64_t key, const float M[16], float out[16]) {
    if (mv_on < 0) { const char* e = getenv("PS2_R2_MV"); mv_on = !(e && *e == '0'); }
    if (!mv_on || (!mv_tab && !(mv_tab = calloc(MV_CAP, sizeof *mv_tab)))) { memcpy(out, M, 64); return; }
    uint32_t f = fr_serial + 1, h = (uint32_t)((key * 0x9E3779B97F4A7C15ull) >> 50) & (MV_CAP - 1);
    for (uint32_t i = 0; i < 32; i++, h = (h + 1) & (MV_CAP - 1)) {
        mv_ent* e = &mv_tab[h];
        if (e->frame && e->key == key) {
            if (e->frame == f) { memcpy(out, e->mp, 64); return; }     /* (another mesh of the same object this frame) */
            if (e->frame + 1 == f) memcpy(e->mp, e->m, 64);
            else memcpy(e->mp, M, 64);
            memcpy(e->m, M, 64);
            e->frame = f;
            memcpy(out, e->mp, 64);
            return;
        }
        if (!e->frame || e->frame + 1 < f) {                          /* (empty or stale: this object's from now on) */
            e->key = key; e->frame = f;
            memcpy(e->m, M, 64); memcpy(e->mp, M, 64);
            memcpy(out, M, 64);
            return;
        }
    }
    memcpy(out, M, 64);
}

static double fr_cap_ms, fr_begin_ms;         /* (stats) this frame's capture time, its frame_begin part */

/* (r2-m6, R6) the particle span hints (R2H_PART) */
#define PART_CLASS 2                           /* render class 2: VU1 program 376109499 (submitter 0x13A1E8, prio 12) */
static void part_hint(ps2_ctx* ctx, int open) {
    adlist l = { .n = 0 };
    ad_hint(&l, R2H_PART, (uint32_t)open, fr_serial);
    uint32_t keep = put_reserve;
    put_reserve = 0;
    if (dmas_put(ctx, 0, 0, l.p, l.n)) { part_open = open; if (open) st.part_spans++; }
    else if (!open) part_open = 0;               /* (the frontend ends the span at the VBlank anyway) */
    put_reserve = keep;
}

void r2_cap_entry(ps2_ctx* ctx) {
    if (!cfg_done) configure();
    if (!fr_open) {
        double tb = stats_on ? now_ms() : 0;
        frame_begin(ctx);
        fr_cap_ms = 0;
        fr_begin_ms = stats_on ? now_ms() - tb : 0;
        fr_cap_ms = fr_begin_ms;
    }
    int mode = fr_mode;
    if (mode == R2_OFF) return;
    double t0 = stats_on ? now_ms() : 0;
    uint32_t e = ctx->r[18].uw[0], prio = ctx->r[16].uw[0];
    int cls = (int)ctx->r[17].uw[0];
    uint32_t idx = (e - RENDER_LIST) / 16u;
    seq_entry(cls);
    if (mode == R2_BRACKET) close_bracket(ctx, cls);
    if (mode == R2_HYBRID) {                     /* (r2-flicker) */
        drop_tail(ctx);
        if (parity_owed && cls >= 0 && !MAINCLASS(cls)) {   /* (no kept run before it) */
            static int ulog = -1;
            if (ulog < 0) ulog = getenv("PS2_R2_UNPAID_LOG") != NULL;
            if (ulog) fprintf(stderr, "[r2] parity unpaid: v%u entry %u class %d after class %d (native %d)\n", ps2_vblank_count(), idx, cls, prev_class, prev_native);
            st.parity_unpaid++; parity_owed = 0; seq_unpaid++;
        }
    }
    {   /* (r2-m6, diagnostics) PS2_R2_DROPCLS=<mask>: drop the entries of these render classes (what do they cost) */
        static int dmask = -1;
        static int drop_ab;                  /* PS2_GPU_AB_EE=1 or 2 (2: only this follows the phases) */
        if (dmask < 0) {
            const char* de = getenv("PS2_R2_DROPCLS"), *ae = getenv("PS2_GPU_AB_EE");
            dmask = de ? (int)strtol(de, NULL, 0) : 0;
            drop_ab = ae && (*ae == '1' || *ae == '2');
        }
        /* (r2-hud) with PS2_GPU_AB=<n> PS2_GPU_AB_EE=1 only in the A phases: the class's cost in one run */
        if (dmask && cls >= 0 && cls < 31 && (dmask >> cls & 1) && (!drop_ab || gpu_ab_phase == 0)) { ps2_w32(ctx, e + 8, 0); ps2_w32(ctx, e + 12, 0); return; }
    }
    /* (r2-m6, R6) the particle class's span in the stream: R2H_PART 1 at its first entry (after the class switch's
     * packets: the particle program is loaded, everything before it is kicked), R2H_PART 0 at the next entry of another
     * class or the frame's end. The frontend draws the particles' triangles inside it natively (gpu_front.c "part") */
    if (part_on && (cls == PART_CLASS) != part_open) part_hint(ctx, cls == PART_CLASS);
    /* (r2-m8, R8) the 2D class (HUD, text) begins: R2H_MARK 1 at its first entry of the frame (after the class switch's
     * alpha / Z clears), where a modern frame resolves its picture (gpu_exec_mft.h: the HUD after the resolve) */
    if (mode == R2_HYBRID && cls == 5 && !mark_2d) {
        adlist l = { .n = 0 };
        ad_hint(&l, R2H_MARK, 1, fr_serial);
        uint32_t keep = put_reserve;
        put_reserve = 0;
        mark_2d = 1;
        dmas_put(ctx, 0, 0, l.p, l.n);
        put_reserve = keep;
    }
    /* (r2-m3, R4) an outline entry generated here (hybrid): its packets into the slot, R2H_OUTLINE, the mesh CALL dropped */
    if (mode == R2_HYBRID && cls == 1 && idx < RENDER_LIST_MAX && om_native[idx] && fr_slot) {
        if (prev_native) owe_epilogue(ctx, cls == prev_class);
        prev_native = 0;
        prev_class = cls;
        uint32_t c1 = ps2_r32(ctx, e + 8), c2 = ps2_r32(ctx, e + 12);
        float w[16], vu8[4];
        r2_oscript* s = c1 && r2_header_parse(ps2_ram, c1, w, vu8) ? outline_for(c1, c2) : NULL;
        uint32_t nb = 0;
        r2_slot* S = fr_slot;
        if (chd_on) chd_outline_begin(c2);
        curve_set();                             /* (chars) the silhouette lines along the tessellated meshes' curves */
        int oex = s && r2_outline_exec(s, r2_header_qw, &fr_block, 0u, om_buf, sizeof om_buf, &nb);
        r2_curve.on = 0;
        if (chd_on) chd_outline_end();
        if (oex && nb && S->nxq + 1 + nb / 16 <= R2_SLOT_XQ) {
            uint32_t off = S->nxq;
            uint32_t n = nb / 16;
            memset(S->xq[off], 0, 16);
            memcpy(S->xq[off], &n, 4);
            memcpy(S->xq[off + 1], om_buf, nb);
            adlist l = { .n = 0 };
            ad_hint(&l, R2H_OUTLINE, (fr_serial % R2_SLOTS) | off << 4, fr_serial);
            /* (r2-m5) the dropped chain's MSCALs flip VIF1's double buffer (3 per batch: an odd count is common): the
             * flips it owes keep the parity of an all-exact frame for every later entry (MSCAL 0 = the outline program's
             * [E] NOP). Without it the exact entries after native outlines unpacked into the other buffer (ep1 hub: a
             * skinned tree after the outlines drawn as shards with the previous texture) */
            uint32_t fl = r2_outline_flips(s);
            if (dmas_put(ctx, fl ? MSCAL(0x0000) : 0, 0, l.p, l.n)) {
                S->nxq += 1 + n;
                ps2_w32(ctx, e + 12, 0);             /* the outline mesh chain; the header (VU uploads only) stays */
                st.outline_native++; seq_nat++;
            } else st.outline_exact++;
        } else st.outline_exact++;
        if (stats_on) { double dt_ = now_ms() - t0; st.cap_ms += dt_; fr_cap_ms += dt_; }
        return;
    }
    int native = 0, why = 0;
    uint32_t handle = 0, c1 = ps2_r32(ctx, e + 8), c2 = ps2_r32(ctx, e + 12);
    float w[16], vu8[4] = { 1, 1, 0, 0 }, M[16];
    static const float I4[16] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 };
    int form = c2 ? 1 : 0, ident = 0, xn = 0;
    uint32_t eflags = 0;
    int prop = idx < RENDER_LIST_MAX && alloc_mark[idx];       /* (r2-m2) an object's entry (glob prelit props) */
    int cand_now = 0;
    fail_bytes = 0;
    if (idx < RENDER_LIST_MAX && c1 && (prop ? kinds_props && c2 && MAINCLASS(cls) : kinds_world)) {
        st.cand++;
        cand_now = 1;
        if (prop) st.cand_props++;
        if (!fr_level_ok || !fr_model_ok) { why = 1; st.exact_level++; }
        else if (!MAINCLASS(cls)) { why = 2; st.exact_class++; }
        else {
            int reason = 0;
            handle = mesh_for(form ? c2 : c1, form, &reason);
            if (!handle) { why = 3; if (reason < 0) st.exact_budget++; else st.exact_decode++; }
            else {
                const r2_mesh* m = r2_mesh_get(handle);
                /* (chars) a character's mesh: skinned, or in the characters' render class (11) - smoother characters */
                if (m && m->smooth && (cls == 11 || m->any_skin)) r2_mesh_character((r2_mesh*)m);
                {   /* (chars, diagnostics) PS2_REIM_TESS_LOG=1: each mesh's first sighting */
                    static int tl = -1;
                    if (tl < 0) { const char* te = getenv("PS2_REIM_TESS_LOG"); tl = te && *te == '1'; }
                    if (tl && m && !m->tlog) {
                        ((r2_mesh*)m)->tlog = 1;
                        fprintf(stderr, "[chars] v%u mesh %08X class %d: %u vertices, lit %d skin %d smooth %d chr %d\n", ps2_vblank_count(),
                                m->addr, cls, m->nvtx, m->any_lit, m->any_skin, m->smooth, m->chr);
                    }
                }
                if (form) {
                    if (!r2_header_parse(ps2_ram, c1, w, vu8)) { why = 4; st.exact_header++; }
                } else {
                    memcpy(w, m->w, sizeof w);
                    vu8[0] = m->fade;
                }
                if (!why && (f2u(vu8[3]) & 0xFFFF)) { why = 5; st.exact_fade++; }   /* 1D10's alternate A+D qword */
                /* (r2-m3) lit / skinned: the light block and the header's bones / UV offsets */
                if (!why && m->lit) {
                    st.cand_lit++;
                    if (!form || (m->any_wide && vu8[0] < 1.0f) || !lits_on) { why = 8; st.exact_lit++; }
                    else if ((xn = lit_extra(m)) < 0) { why = 8; st.exact_lit++; st.lit_reason[-xn]++; xn = 0; }
                }
                if (!why && prop && !outlined_native) {
                    /* outlined objects stay exact (R3): rigid ones by the world matrix, skinned ones by a bone */
                    int skinned = m->any_skin;
                    uint32_t b0 = 0;
                    for (uint32_t b = 0; b < m->nb && !b0; b++) if (m->b[b].skin) b0 = m->b[b].bone[0];
                    if (skinned ? b0 && oq_has(r2_header_qw(b0 + 3)) : outlined(w)) { why = 7; st.exact_outline++; }
                }
                if (!why) {
                    ident = !memcmp(w, I4, sizeof w);
                    if (ident) memcpy(M, fr_block.clip, sizeof M);   /* (I x C is C exactly: products by 1, sums with 0) */
                    else r2_matmul_fast(w, fr_block.clip, M);
                    if (m->any_skin ? !skin_inside_guard(m, M) : !inside_guard(m, M)) {
                        if (clip_on) eflags |= R2E_CLIP;    /* (r2-m2) GPU-clipped triangles (shaders/r2.hlsl r2_gs_clip) */
                        /* (r2-m5b) the VU's verdict per triangle: R2 draws the strip ones (run tables: no geometry stage),
                         * the VU clipper's own packets the clipped ones (r2_clip.c) */
                        else if (fans_now() && !m->any_skin && clip_fans(m, M, vu8[0])) {
                            eflags |= R2E_CLIP | R2E_RUNS | (fan_o.tris ? R2E_FANS : 0);
                            if (!fan_o.tris) st.guard_clean++;
                        }
                        else if (gclean_on && !m->any_skin && guard_clean(m, M)) { eflags |= R2E_CLIP; st.guard_clean++; }   /* (r2-m5) */
                        else { why = 6; st.exact_guard++; }
                    }
                }
                if (!why) native = 1;
                {   /* (chars, diagnostics) PS2_REIM_TESS_LOG=1: why a character mesh stays exact (once per mesh and reason) */
                    static int tl2 = -1;
                    if (tl2 < 0) { const char* te = getenv("PS2_REIM_TESS_LOG"); tl2 = te && *te == '1'; }
                    if (tl2 && m && m->chr && (m->tlog & 2) == 0 && why) {
                        ((r2_mesh*)m)->tlog |= 2;
                        fprintf(stderr, "[chars] v%u mesh %08X class %d stays exact: why %d\n", ps2_vblank_count(), m->addr, cls, why);
                    }
                }
            }
        }
    }
    if (native && mode == R2_BRACKET) {
        /* (r2-m2) a bracket ends at the next entry's hook, after a render class switch's packets (class end / begin
         * functions: the shadow pipeline's channel shuffles, stencil init) or the frame's last class end: they must not
         * fall inside it (the A/B replay would skip them). The last entry before a class switch stays unbracketed. */
        uint32_t next = ctx->r[20].uw[0] > 1 ? ps2_r32(ctx, ctx->r[21].uw[0] + 4) : 0;
        uint32_t np = next ? ps2_r32(ctx, next) : 0xFFFFFFFFu;
        if (!next || np > 25 || (int)ps2_r32(ctx, CLASS_TABLE + np * 4) != cls) { native = 0; st.exact_bracket++; }
    }
    int last_x = 0;
    if (native && mode == R2_HYBRID && keep_chains() && run_programs(ctx, cls)) {
        /* (r2-flicker) a kept chain's last packet is still pending in the VU after it (the main program kicks a batch's
         * packet at its next run): drop_tail flushes it at the next entry's hook - which must come before a class switch's
         * packets, so the last entry before a switch (or the frame's end) stays exact, as in bracket mode */
        uint32_t nx = ctx->r[20].uw[0] > 1 ? ps2_r32(ctx, ctx->r[21].uw[0] + 4) : 0;
        uint32_t np = nx ? ps2_r32(ctx, nx) : 0xFFFFFFFFu;
        if (!nx || np > 25 || (int)ps2_r32(ctx, CLASS_TABLE + np * 4) != cls) { native = 0; st.exact_last++; last_x = 1; }
    }
    if (native && prop) st.native_props++;
    if (native) stray_check(r2_mesh_get(handle), M, eflags, xn, c1, c2, form, cls, idx, fan_rt);
    if (cand_now) {                              /* (r2-m5) census: vertices native / exact by reason (undecoded: ~bytes / 45) */
        const r2_mesh* cm = handle ? r2_mesh_get(handle) : NULL;
        if (!cm && why == 2 && stats_on && r2_mesh_hash(ps2_ram, form ? c2 : c1)) fail_bytes = r2_hash_bytes;   /* (another class) */
        double nv = cm ? (double)cm->nvtx : (double)fail_bytes / 45.0;
        if (native) st.v_native += nv;
        else st.v_exact[why < 10 ? why : 9] += nv;
    }
    if (!last_x && MAINCLASS(cls)) nat_note(c1, c2, native);   /* (r2-flicker: before_foreign's prediction) */
    if (!native) {
        if (mode == R2_HYBRID && prev_native) owe_epilogue(ctx, cls == prev_class);
        prev_native = 0;
        prev_class = cls;
        if (stats_on) { double dt_ = now_ms() - t0; st.cap_ms += dt_; fr_cap_ms += dt_; }
        return;
    }
    const r2_mesh* m = r2_mesh_get(handle);
    adlist l = { .n = 0 };
    if (mode == R2_HYBRID) {
        /* (r2-m2) the entry's data into the scene slot; the stream gets one R2H_RUN hint per run */
        r2_slot* S = fr_slot;
        int start = !prev_native;
        uint32_t fq = (eflags & R2E_FANS) ? fan_o.n / 16u : 0u;   /* (r2-m5b) the VU clipper's packets (qwords) */
        static int fdrop = -1;                       /* (diagnostics) PS2_R2_FANS_DROP=1: the packets are not drawn */
        if (fdrop < 0) { const char* e = getenv("PS2_R2_FANS_DROP"); fdrop = e ? atoi(e) : 0; }
        if (fdrop == 1) fq = 0;                      /* (2: the run ends and the epilogue follows, but no packets) */
        uint32_t rq = (eflags & R2E_RUNS) ? (fan_rt[0] + 3) / 4 : 0u;   /* (r2-m5b) the run table (qwords) */
        if (!S || S->nent >= R2_SLOT_ENTS || (start && S->nrun >= R2_SLOT_RUNS) || S->nxq + (uint32_t)xn + (fq ? 1 + fq : 0) + rq > R2_SLOT_XQ) {
            st.exact_dmas++;
            if (prev_native) owe_epilogue(ctx, cls == prev_class);
            prev_native = 0;
            prev_class = cls;
            if (stats_on) { double dt_ = now_ms() - t0; st.cap_ms += dt_; fr_cap_ms += dt_; }
            return;
        }
        if (start) {
            int flush = MAINCLASS(prev_class);   /* the previous exact mesh's pending tail first, as in an all-exact frame */
            ad_hint(&l, R2H_RUN, (fr_serial % R2_SLOTS) | S->nrun << 4, fr_serial);
            if (!dmas_put(ctx, flush ? MSCAL(0x3AB0) : 0, flush ? MSCAL(0x0000) : 0, l.p, l.n)) {
                st.exact_dmas++;
                prev_class = cls;
                if (stats_on) { double dt_ = now_ms() - t0; st.cap_ms += dt_; fr_cap_ms += dt_; }
                return;
            }
            S->run_first[S->nrun] = S->nent;
            S->run_count[S->nrun] = 0;
            S->nrun++;
            st.runs++;
        }
        if (fq) {
            /* (r2-m5b) the triangles the VU clips: its clipper's packets (r2_clip.c) in the slot, decoded by the GS thread
             * after the run's segment (R2H_OUTLINE: gs_draw.c); the run ends at this entry (the game's order) */
            uint32_t off = S->nxq;
            adlist lf = { .n = 0 };
            ad_hint(&lf, R2H_OUTLINE, (fr_serial % R2_SLOTS) | off << 4, fr_serial);
            if (fdrop != 2 && !dmas_put(ctx, 0, 0, lf.p, lf.n)) {   /* (an empty run if it started here: harmless) */
                st.exact_dmas++;
                prev_native = 0;
                prev_class = cls;
                if (stats_on) { double dt_ = now_ms() - t0; st.cap_ms += dt_; fr_cap_ms += dt_; }
                return;
            }
            memset(S->xq[off], 0, 16);
            memcpy(S->xq[off], &fq, 4);
            memcpy(S->xq[off + 1], fan_buf, (size_t)fq * 16);
            S->nxq += 1 + fq;
            st.fan_kicked++;
            st.fan_qw += fq;
        }
        if (eflags & R2E_FANS) { st.fan_ents++; st.fan_tris += fan_o.tris; }
        seq_nat++;
        r2_slot_ent* se = &S->ent[S->nent++];
        memcpy(se->m, M, sizeof M);
        mv_prev((uint64_t)c1 << 32 | c2, M, se->prev);   /* (r2-m8) motion vectors */
        se->fade = vu8[0];
        se->handle = handle;
        se->addr = (form ? c2 : c1) | (uint32_t)form << 31;
        se->flags = eflags;
        se->xoff = S->nxq;
        se->xn = (uint32_t)xn;
        if (xn) { memcpy(S->xq[S->nxq], xbuf, (size_t)xn * 16); S->nxq += (uint32_t)xn; st.native_lit++; }
        se->pad[0] = 0;
        if (rq) {                                    /* (r2-m5b) the run table: slot qword index + 1 */
            se->pad[0] = S->nxq + 1;
            memset(S->xq[S->nxq + rq - 1], 0, 16);
            memcpy(S->xq[S->nxq], fan_rt, (size_t)fan_rt[0] * 4);
            S->nxq += rq;
        }
        S->run_count[S->nrun - 1]++;
        st.native++;
        if (eflags & R2E_CLIP) st.clipped++;
        prev_native = 1;
        prev_class = cls;
        epi_pass = m->b[m->nb - 1].pass[m->last_pass];
        epi_due = 1;
        if (fq) {
            /* (r2-m5b) after the fans: their last packet (pass A of the last sub-batch that kicked any) is the VU's own last
             * state when that is the mesh's last sub-batch; otherwise the epilogue follows them now */
            if (fan_last == m->nb) { epi_due = 0; flush_vif(ctx, 1 + next_switches(ctx, cls)); }
            else owe_epilogue(ctx, 1 + next_switches(ctx, cls));
            prev_native = 0;
            drop_chain(ctx, m, e, form, cls);
            if (stats_on) { double dt_ = now_ms() - t0; st.cap_ms += dt_; fr_cap_ms += dt_; }
            return;
        }
        /* the state epilogue now when the next entry will be exact (ahead of a class switch's own packets) */
        uint32_t next = ctx->r[20].uw[0] > 1 ? ps2_r32(ctx, ctx->r[21].uw[0] + 4) : 0;
        if (!next || !likely_native(ctx, next)) owe_epilogue(ctx, 1 + next_switches(ctx, cls));
        drop_chain(ctx, m, e, form, cls);
        if (stats_on) { double dt_ = now_ms() - t0; st.cap_ms += dt_; fr_cap_ms += dt_; }
        return;
    }
    if (!fr_block_sent) {
        const uint32_t* fw = (const uint32_t*)&fr_block;
        ad_hint(&l, R2H_FRAME, R2_FRAME_WORDS, fr_serial);
        for (uint32_t i = 0; i < R2_FRAME_WORDS; i++) ad_hint(&l, R2H_DATA, i, fw[i]);
        bxq_n = 0;
    }
    /* (r2-m3) the entry's extra qwords: once per frame and content (an object's meshes share one palette), as an
     * R2H_XQ block before the entry, which names it by its index. The game's frame builder (360 KB) must keep room for
     * the rest of the frame: blocks are only written while 64 KB stay free (else the entry stays exact). */
    uint32_t xid = 0;
    if (xn) {
        uint64_t h = 0xCBF29CE484222325ull ^ (uint64_t)xn;
        const uint32_t* xw = (const uint32_t*)xbuf;
        for (int i = 0; i < xn * 4; i++) { h ^= xw[i]; h *= 0x100000001B3ull; h ^= h >> 29; }
        while (xid < bxq_n && bxq_hash[xid] != h) xid++;
        if (xid == bxq_n) {
            int ok = bxq_n < BXQ_MAX;
            uint32_t k2 = 0;
            static int rsv = -1;
            if (rsv < 0) { const char* re = getenv("PS2_R2_XQ_RESERVE"); rsv = re ? atoi(re) : 65536; }
            put_reserve = (uint32_t)rsv;
            for (uint32_t i = 0; ok && i < (uint32_t)xn * 4 + 1;) {
                adlist x = { .n = 0 };
                if (!i) { ad_hint(&x, R2H_XQ, bxq_n, (uint32_t)xn); i = 1; }
                for (; i < (uint32_t)xn * 4 + 1 && x.n < 64; i++) ad_hint(&x, R2H_DATA, k2++, xw[i - 1]);
                ok = dmas_put(ctx, 0, 0, x.p, x.n);
            }
            put_reserve = 0;
            if (!ok) {                       /* (a partial block: the frontend ignores it, the next block resets it) */
                st.exact_dmas++;
                prev_native = 0;
                prev_class = cls;
                if (stats_on) { double dt_ = now_ms() - t0; st.cap_ms += dt_; fr_cap_ms += dt_; }
                return;
            }
            bxq_hash[bxq_n++] = h;
        }
    }
    /* bracket mode: the entry's data inline (offline replays of recordings need them in the stream) */
    (void)m;
    int fade = vu8[0] != 1.0f;
    uint32_t flags = (ident ? R2D_IDENTITY : 0) | (fade ? R2D_FADE : 0) | (eflags & R2E_CLIP ? R2D_CLIP : 0) | (xn ? R2D_EXTRA : 0) |
                     (eflags & R2E_FANS ? R2D_FANS : 0);
    ad_hint(&l, R2H_BEGIN, flags, handle);
    uint32_t k = 0;
    if (fade) ad_hint(&l, R2H_DATA, k++, f2u(vu8[0]));
    if (!ident) for (int i = 0; i < 16; i++) ad_hint(&l, R2H_DATA, k++, f2u(w[i]));
    ad_hint(&l, R2H_DATA, k++, (form ? c2 : c1) | (uint32_t)form << 31);
    if (xn) ad_hint(&l, R2H_DATA, k++, xid);
    /* the previous exact mesh's pending tail first: it must not fall inside this entry's bracket */
    int run_start = !prev_native && MAINCLASS(prev_class);
    /* (r2-m3) bracket mode's inline words fill the game's 360 KB frame builder (ep3 hub: 8 KB left at the frame's end;
     * less hung the game): an entry is bracketed only while 32 KB stay free (its END is written regardless) */
    put_reserve = 32768;
    int put_ok = dmas_put(ctx, run_start ? MSCAL(0x3AB0) : 0, run_start ? MSCAL(0x0000) : 0, l.p, l.n);
    put_reserve = 0;
    if (!put_ok) {
        st.exact_dmas++;
        prev_native = 0;
        prev_class = cls;
        if (stats_on) { double dt_ = now_ms() - t0; st.cap_ms += dt_; fr_cap_ms += dt_; }
        return;
    }
    fr_block_sent = 1;
    st.native++;
    bracket_open = 1;
    prev_native = 1;
    prev_class = cls;
    if (stats_on) { double dt_ = now_ms() - t0; st.cap_ms += dt_; fr_cap_ms += dt_; }
}

void r2_cap_done(ps2_ctx* ctx) {
    if (fr_open && fr_mode != R2_OFF) {                 /* (r2-m3, stats) the frame builder's free space at the frame's end */
        uint32_t fe = ps2_r32(ctx, DMAS + 0x00) - ps2_r32(ctx, DMAS + 0x0C);
        if (!st.dmas_min_free || fe < st.dmas_min_free) st.dmas_min_free = fe;
    }
    if (fr_open && fr_mode != R2_OFF && part_open) part_hint(ctx, 0);   /* (r2-m6) */
    if (fr_open && fr_mode == R2_BRACKET) close_bracket(ctx, -1);
    if (fr_open && fr_mode == R2_HYBRID) owe_epilogue(ctx, 0);
    if (fr_open && fr_slot) {                     /* publish the frame's scene slot (the chain is kicked after this) */
        __atomic_store_n(&fr_slot->serial, fr_serial, __ATOMIC_RELEASE);
        fr_slot = NULL;
    }
    if (stats_on && fr_open && fr_cap_ms > 3.0)       /* (a slow capture: its parts) */
        fprintf(stderr, "[r2] slow capture v%u: %.2f ms (frame begin %.2f, decode %.2f)\n", ps2_vblank_count(), fr_cap_ms,
                fr_begin_ms, fr_decode_ms);
    frame_reset();
    if (stats_on) {
        static uint32_t last_vb;
        uint32_t vb = ps2_vblank_count();
        if (vb - last_vb >= 60) {
            last_vb = vb;
            char line[1600];
            r2_stats_line(line, sizeof line);
            fprintf(stderr, "[r2] v%u %s\n", vb, line);
            memset(&st, 0, sizeof st);
        }
    }
}

void r2_stats_line(char* buf, size_t n) {
    const r2_stats* s = &st;
    double f = s->frames ? (double)s->frames : 1.0;
    double vt = s->v_native;
    for (int i = 0; i < 10; i++) vt += s->v_exact[i];
    int o = snprintf(buf, n, "mode %d gen %u: per frame %.0f candidates (%.0f props), %.0f native (%.0f props, %.1f clipped, %.1f guard-clean; %.1f runs, %.1f "
                             "epilogues; kept chains %.1f, exact last %.1f, parity unpaid %u), exact: level %.0f class %.0f decode %.0f budget %.0f header %.0f fade %.0f guard %.0f outline %.1f dmas %.0f; "
                             "outlines %.1f (%.1f parsed, %.1f native, %.1f exact; scripts %u, bad %u); lit %.1f candidates %.1f native %.1f exact (light set %u, bone %u, TEX0 swap %u); decoded %u (failed %u, %.1f ms, stale %u); capture %.3f ms/frame, hints %.1f KB/frame, builder free >= %u KB; census: native %.1f%% of %.0f vertices, exact level %.0f class %.0f decode %.0f header %.0f fade %.0f guard %.0f outline %.0f lit %.0f",
                     r2_mode, r2_store_gen(), s->cand / f, s->cand_props / f, s->native / f, s->native_props / f, s->clipped / f, s->guard_clean / f, s->runs / f,
                     s->epilogues / f, s->chains_run / f, s->exact_last / f, s->parity_unpaid, s->exact_level / f, s->exact_class / f, s->exact_decode / f, s->exact_budget / f, s->exact_header / f,
                     s->exact_fade / f, s->exact_guard / f, s->exact_outline / f, s->exact_dmas / f, s->outlines / f, s->outlines_parsed / f,
                     s->outline_native / f, s->outline_exact / f, s->outline_decoded, s->outline_bad,
                     s->cand_lit / f, s->native_lit / f, s->exact_lit / f, s->lit_reason[1], s->lit_reason[2], s->lit_reason[3],
                     s->decoded, s->decode_fail, s->decode_ms, s->stale, s->cap_ms / f, s->bytes_hint / f / 1024.0, s->dmas_min_free / 1024,
                     100.0 * s->v_native / (vt > 0 ? vt : 1), vt / f, s->v_exact[1] / f, s->v_exact[2] / f, s->v_exact[3] / f, s->v_exact[4] / f,
                     s->v_exact[5] / f, s->v_exact[6] / f, s->v_exact[7] / f, s->v_exact[8] / f);
    for (int r = 1; r < R2M_N && o > 0 && (size_t)o < n; r++)
        if (s->reason[r]) o += snprintf(buf + o, n - (size_t)o, " [%s %u]", r2m_reason[r], s->reason[r]);
    if (o > 0 && (size_t)o < n) o += snprintf(buf + o, n - (size_t)o, "; particle spans %.2f/frame", s->part_spans / f);   /* (r2-m6) */
    if (o > 0 && (size_t)o < n)                        /* (r2-m5b) */
        snprintf(buf + o, n - (size_t)o, "; clipper: %.1f entries/frame (%.1f with fans), %.1f triangles, %.1f KB packets, %.3f ms; no: kind %u w %u full %u size %u Z %u Q %u",
                 s->fan_ents / f, s->fan_kicked / f, s->fan_tris / f, s->fan_qw * 16.0 / 1024.0 / f, s->fan_ms / f, s->fan_no[1], s->fan_no[2], s->fan_no[3], s->fan_no[4], s->fan_no[5], s->fan_no[6]);
}
