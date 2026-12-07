/* Asynchronous GS: the GS register/image stream executes on its own host thread.
 *
 * On the PS2 the GS draws in parallel with the EE and the VUs; here the EE thread (which also runs
 * VIF and the VU microprograms) only queues what reaches the GS - register writes and IMAGE data
 * in GIF order - and this thread executes it with gs_exec_* (gs_draw.c), large primitives shared
 * with the pixel workers (gs_draw_pixel.c). Every GS-side effect the EE can observe stays in order:
 *  - SIGNAL / FINISH / LABEL only change CSR / SIGLBLID and raise INTC_GS. They are executed on the
 *    EE thread at the moment they are queued, exactly when the synchronous GS executed them.
 *  - Local->host transfers (gs_image_read) and CSR.RESET wait until the queue is empty (gs_sync).
 *  - The picture for a VBlank is taken at the VBlank's place in the stream (gs_queue_vsync, with a
 *    snapshot of the display registers) and composed once everything before it is drawn (a job in
 *    the deferred-drawing queue, see vblank_picture), so it shows exactly what a synchronous GS
 *    would have shown at that VBlank. The EE thread waits at a VBlank while the previous one has
 *    not been presented yet: the GS never falls more than one frame behind.
 *
 * The queue is a single-producer/single-consumer ring of 16-byte slots: a register write is one
 * slot, IMAGE data is a header slot followed by the data (never wrapping: a SKIP slot pads to the
 * end of the ring first). Positions are free-running slot counters. The producer publishes in
 * batches (every PUBLISH_EVERY slots, and after IMAGE data, syncs and VBlanks); both sides spin
 * before they block in WaitOnAddress. */
#include "gs_draw.h"
#include "perf.h"
#include "gfx_async.h"
#include "gif_parse.h"
#include "movie_layer.h"

#include <intrin.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <windows.h>

#define Q_SLOTS        (1u << 18)       /* 4 MB of 16-byte slots */
#define Q_MASK         (Q_SLOTS - 1)
#define IMAGE_CHUNK    (16384u * 16u)   /* bytes per IMAGE record (a larger write is split) */
#define PUBLISH_EVERY  256
#define SPINS          4000             /* pause iterations before blocking */

enum { K_IMAGE = 0x100, K_SKIP, K_VSYNC, K_SYNC, K_GIF };   /* (pc-fps2) K_GIF: a raw PATH1 packet (gif_parse.h) */
enum { R_XYZF2 = 0x04, R_XYZ2 = 0x05, R_SIGNAL = 0x60, R_FINISH = 0x61, R_LABEL = 0x62 };

typedef struct { uint32_t kind, len; uint64_t v; } slot;   /* kind: register number or K_* */

static slot* q;
static int async_on;
static uint32_t wr_local, unpublished;             /* producer */
static _Atomic uint32_t q_wr;                      /* published by the producer */
static _Atomic uint32_t q_rd;                      /* consumer: everything before this has executed */
static _Atomic int gs_sleeping, ee_waiting;
static _Atomic uint32_t vsync_queued, vsync_done;  /* VBlank pictures queued / presented */
static gs_present_fn present;
static HANDLE thread;

int gs_async(void) { return async_on; }
void* gs_thread_os_handle(void) { return async_on ? thread : NULL; }   /* for the profiler (perf.c) */

/* ---- producer (EE thread) ------------------------------------------------------------------------ */

static void publish(void) {
    unpublished = 0;
    atomic_store_explicit(&q_wr, wr_local, memory_order_seq_cst);
    if (atomic_load_explicit(&gs_sleeping, memory_order_seq_cst)) WakeByAddressSingle((PVOID)&q_wr);
}

/* (fastload) the EE's waits for the GS thread by reason (TSC ticks): 0 queue full, 1 sync, 2 previous picture not presented;
 * read by load_log.c (PS2_LOAD_LOG) */
static uint64_t ee_wait_ticks[3];
void gs_wait_totals(uint64_t out[3]) { for (int k = 0; k < 3; k++) out[k] = ee_wait_ticks[k]; }

static void (*wait_hook)(void);
void gs_set_wait_hook(void (*fn)(void)) { wait_hook = fn; }

/* Block until `*addr` != `val`, spinning first. The other side wakes us when `ee_waiting` is set.
 * While blocked, the wait hook runs about every millisecond: the GS thread can fall behind for
 * whole seconds on a loaded host, and the IOP (sound streams) must not stop with the EE. */
static void ee_wait_change(_Atomic uint32_t* addr, uint32_t val) {
    for (int i = 0; i < SPINS; i++) {
        if (atomic_load_explicit(addr, memory_order_acquire) != val) return;
        _mm_pause();
    }
    atomic_store_explicit(&ee_waiting, 1, memory_order_seq_cst);
    while (atomic_load_explicit(addr, memory_order_seq_cst) == val) {
        WaitOnAddress((volatile VOID*)addr, &val, sizeof val, wait_hook ? 1 : 10);
        if (wait_hook && atomic_load_explicit(addr, memory_order_seq_cst) == val) wait_hook();
    }
    atomic_store_explicit(&ee_waiting, 0, memory_order_relaxed);
}

/* Room for n contiguous slots at the write position (padding to the end of the ring if needed).
 * The free space last seen is remembered (room_end), so the consumer's counter - a cache line the
 * GS thread writes - is only read when that runs out, not on every register write. */
static uint32_t room_end;                               /* wr_local may grow up to this */

static slot* reserve(uint32_t n) {
    uint32_t pos = wr_local & Q_MASK;
    uint32_t pad = pos + n > Q_SLOTS ? Q_SLOTS - pos : 0;
    while ((int32_t)(room_end - (wr_local + pad + n)) < 0) {
        uint32_t rd = atomic_load_explicit(&q_rd, memory_order_acquire);
        room_end = rd + Q_SLOTS;
        if ((int32_t)(room_end - (wr_local + pad + n)) >= 0) break;
        publish();                                      /* full: let the GS thread catch up */
        int prev = perf_enter(PERF_GSWAIT);
        uint64_t w0 = __rdtsc();
        ee_wait_change(&q_rd, rd);
        ee_wait_ticks[0] += __rdtsc() - w0;
        perf_leave(prev);
    }
    if (pad) {
        q[pos].kind = K_SKIP;
        wr_local += pad;
    }
    return &q[wr_local & Q_MASK];
}

void gs_record_reg(uint32_t r, uint64_t v);       /* gs_record.c */
void gs_record_image(const void* data, uint32_t bytes);
void gs_record_vsync(uint32_t vblank);
extern uint64_t gs_reg_mirror[0x64];             /* gs_record.c: every register as last written */
extern int gs_recording;

/* (pc-fps2) the queue's producer is the graphics worker while it owns the GS (gfx_async.h): the EE waits for it first */
#define EE_WAIT_WORKER() do { if (gfx_owned && !gfx_on_worker()) gfx_wait_fn(); } while (0)

void gs_write_reg(uint32_t r, uint64_t v) {
    EE_WAIT_WORKER();
    /* (pc-fps2) with the GS thread the mirror is kept where the registers execute (raw PATH1 packets are parsed there);
     * SIGNAL / FINISH / LABEL execute here */
    if (r < 0x64 && (!async_on || (r >= R_SIGNAL && r <= R_LABEL))) gs_reg_mirror[r] = v;
    if (gs_recording) gs_record_reg(r, v);
    if (r == R_SIGNAL || r == R_FINISH || r == R_LABEL) {   /* CSR events: on the EE's timeline */
        if (gfx_owned && gfx_on_worker()) { gfx_defer_fn(GFX_EV_GSREG, r, v); return; }   /* (pc-fps2) */
        gs_exec_write_reg(r, v);
        return;
    }
    if (!async_on) { gs_exec_write_reg(r, v); return; }
    /* one slot never needs padding: only check the remembered free space (reserve when it runs out) */
    slot* s = (int32_t)(room_end - (wr_local + 1)) >= 0 ? &q[wr_local & Q_MASK] : reserve(1);
    s->kind = r;
    s->v = v;
    wr_local++;
    /* published in chunks (and at the end of every IMAGE transfer, sync and VBlank): a fenced store
     * per primitive costs the EE more than the GS gains from starting a few microseconds earlier */
    if (++unpublished >= PUBLISH_EVERY) publish();
}

void gs_image_write(const void* data, uint32_t bytes) {
    EE_WAIT_WORKER();
    if (gs_recording) gs_record_image(data, bytes);
    if (!async_on) { gs_exec_image_write(data, bytes); return; }
    const uint8_t* p = data;
    while (bytes) {
        uint32_t n = bytes < IMAGE_CHUNK ? bytes : IMAGE_CHUNK;
        uint32_t slots = 1 + (n + 15) / 16;
        slot* s = reserve(slots);
        s->kind = K_IMAGE;
        s->len = n;
        memcpy(s + 1, p, n);
        wr_local += slots;
        p += n;
        bytes -= n;
    }
    publish();
}

/* (pc-fps2) the graphics worker at the end of its job: what it queued goes to the GS thread now */
void gs_publish(void) { if (async_on && unpublished) publish(); }

/* (pc-fps2) A whole GIF packet (qwc qwords at qword `addr` of a ring of ring_qw qwords, VU1 memory for PATH1) queued
 * raw: the GS thread parses it (gif_parse.h). 0 = not now (no GS thread, recording): the caller parses it itself.
 * check: PS2_GIF_CHECK's hash of the caller's own parse of it (0 = none), compared by the GS thread. */
int gs_gif_packet(const uint8_t* ring, uint32_t addr, uint32_t ring_qw, uint32_t qwc, uint64_t check) {
    if (!async_on || gs_recording || qwc + 1 >= Q_SLOTS / 4) return 0;
    EE_WAIT_WORKER();
    slot* s = reserve(1 + qwc);
    s->kind = K_GIF;
    s->len = qwc;
    s->v = check;
    uint8_t* d = (uint8_t*)(s + 1);
    for (uint32_t done = 0; done < qwc;) {
        uint32_t a = (addr + done) & (ring_qw - 1), c = ring_qw - a;
        if (c > qwc - done) c = qwc - done;
        memcpy(d + (size_t)done * 16, ring + (size_t)a * 16, (size_t)c * 16);
        done += c;
    }
    wr_local += 1 + qwc;
    unpublished += 1 + qwc;
    if (unpublished >= PUBLISH_EVERY) publish();
    return 1;
}

void gs_sync(void) {
    EE_WAIT_WORKER();
    static uint32_t synced_at = ~0u;                    /* wr_local after the last completed sync */
    if (!async_on || wr_local == synced_at) return;     /* nothing sent since: still in sync */
    slot* s = reserve(1);                               /* the GS thread finishes deferred drawing too */
    s->kind = K_SYNC;
    wr_local++;
    publish();
    uint32_t rd = atomic_load_explicit(&q_rd, memory_order_acquire);
    int prev = perf_enter(PERF_GSWAIT);
    uint64_t w0 = __rdtsc();
    while (rd != wr_local) {
        ee_wait_change(&q_rd, rd);
        rd = atomic_load_explicit(&q_rd, memory_order_acquire);
    }
    ee_wait_ticks[1] += __rdtsc() - w0;
    perf_leave(prev);
    synced_at = wr_local;
}

static void (*volatile read_hook)(void);
void gs_set_read_hook(void (*fn)(void)) { read_hook = fn; }

void gs_sync_memory(void) {
    gs_sync();
    void (*h)(void) = read_hook;
    if (h) h();                                         /* (GPU backend: GPU-drawn data into gs_vram) */
}

uint32_t gs_image_read(void* data, uint32_t bytes) {
    gs_sync_memory();
    return gs_exec_image_read(data, bytes);
}

static int64_t vsync_time;                              /* (pc-pacing) EE: the next VBlank's due time (QPC) */
static int64_t vsync_qpc_now;                           /* GS thread: the due time of the VBlank at the hook */
void gs_set_vsync_time(int64_t qpc) { vsync_time = qpc; }
int64_t gs_vsync_qpc(void) { return vsync_qpc_now; }

int fastload_vsync_drop(uint32_t vblank) __attribute__((weak));   /* (fastload.c: loads do not wait for loading-screen pictures) */

void gs_queue_vsync(uint32_t vblank) {
    EE_WAIT_WORKER();
    gs_record_vsync(vblank);                            /* PS2_GS_RECORD (gs_record.c) */
    /* at most one picture in flight: wait for the previous VBlank's to be presented (pc-fps2: two in flight, also with
     * a 32 MB queue, measured no faster - the GPU frontend thread is the limit then) */
    uint32_t done = atomic_load_explicit(&vsync_done, memory_order_acquire);
    if (vsync_queued != done && fastload_vsync_drop && !gs_recording && fastload_vsync_drop(vblank)) {   /* (fastload) */
        publish();                                      /* (a load: the newer picture comes next) */
        return;
    }
    if (vsync_queued != done) {
        publish();
        int prev = perf_enter(PERF_GSWAIT);
        uint64_t w0 = __rdtsc();
        while ((done = atomic_load_explicit(&vsync_done, memory_order_acquire)) != vsync_queued)
            ee_wait_change(&vsync_done, done);
        ee_wait_ticks[2] += __rdtsc() - w0;
        perf_leave(prev);
    }
    uint32_t slots = 1 + GS_PRIV_SNAPSHOT * 8 / 16;
    slot* s = reserve(slots);
    s->kind = K_VSYNC;
    s->len = vblank;
    s->v = (uint64_t)vsync_time;                        /* (pc-pacing) when it was due: the paced present */
    gs_priv_snapshot((uint64_t*)(void*)(s + 1));
    wr_local += slots;
    vsync_queued++;
    publish();
}

/* ---- consumer (GS thread) ------------------------------------------------------------------------ */

/* The picture of a VBlank: composed and presented by a pixel worker once everything the GS was sent
 * before the VBlank is drawn (gs_draw_queue_job), so this thread goes on with the next frame
 * instead of waiting for the drawing to drain. At most one is in flight (gs_queue_vsync waits for the
 * previous one to be presented), so pictures are composed one after another (gs_compose and
 * deinterlace keep static state) and the ring of 4 is never reused early. */
typedef struct { gs_display_snap snap; uint32_t vblank; int content43; } picture;
static picture pictures[4];
static uint32_t picture_next;
static int present_43;                   /* ASPECT_4_3 hint state of the picture being presented */

/* The present callback asks whether its picture is 4:3 content (gs_hint.h): the hint state at that
 * VBlank's place in the stream (synchronous GS: the state now). */
int gs_picture_content43(void) { return async_on ? present_43 : gs_hint_content43(); }

static void picture_done(void) {
    atomic_fetch_add_explicit(&vsync_done, 1, memory_order_seq_cst);
    if (atomic_load_explicit(&ee_waiting, memory_order_seq_cst)) WakeByAddressAll((PVOID)&vsync_done);
}

/* The GPU backend's pictures (gs_set_vblank_hook): the hook runs on this thread at the VBlank's place
 * in the stream, the picture is presented later by the render thread, which reports it here. */
static gs_vblank_hook_fn volatile vblank_hook;
void gs_set_vblank_hook(gs_vblank_hook_fn fn) { vblank_hook = fn; }
void gs_picture_presented(void) { picture_done(); }

static void picture_run(void* arg) {
    const picture* p = arg;
    static uint32_t frame[1024 * 1024];
    int w = 0, h = 0;
    int ok = gs_compose(&p->snap, frame, 1024, &w, &h);
    present_43 = p->content43;
    if (present) present(frame, ok, w, h, p->vblank);
    picture_done();
}

static void vblank_picture(const slot* s) {
    if (perf_burn_hook) perf_burn_hook(1);         /* PS2_PERF_BURN_GS headroom test */
    movie_gs_vblank(s->len);                       /* (pc-small) the decoded movie picture for this VBlank, if any */
    gs_vblank_hook_fn hook = vblank_hook;
    if (hook) {                                    /* GPU backend: it composes and presents (picture_done later) */
        static gs_display_snap snap;
        gs_display_snapshot(&snap, (const uint64_t*)(const void*)(s + 1));
        present_43 = gs_hint_content43();
        vsync_qpc_now = (int64_t)s->v;
        hook(&snap, s->len, present_43);
        return;
    }
    picture* p = &pictures[picture_next++ & 3];
    gs_display_snapshot(&p->snap, (const uint64_t*)(const void*)(s + 1));
    p->vblank = s->len;
    p->content43 = gs_hint_content43();
    uint64_t reads[8] = { 0 };
    gs_display_pages(p->snap.priv, reads);         /* transfers into the shown buffers wait for it */
    gs_draw_queue_job(picture_run, p, reads);
}

/* (pc-fps2) raw PATH1 packets (K_GIF): parsed here with the same code as gif.c (gif_parse.h) */
static void exec_reg(uint32_t r, uint64_t v) {
    if (r < 0x64) gs_reg_mirror[r] = v;
    gs_exec_write_reg(r, v);
}
static uint64_t chk_acc;
static uint64_t chk_packets, chk_bad;
static void chk_reg(uint32_t r, uint64_t v) { chk_acc = gifp_hash_reg(chk_acc, r, v); }
static void chk_img(const void* d, uint32_t n) { chk_acc = gifp_hash_bytes(chk_acc, d, n); }
static void gif_check_packet(const slot* s) {         /* PS2_GIF_CHECK: this parse == the producer's own (gif.c) */
    chk_acc = GIFP_HASH_SEED;
    gifp_packet_run((const uint8_t*)(s + 1), s->len, chk_reg, chk_img);
    chk_packets++;
    if (chk_acc != s->v && chk_bad++ < 10)
        fprintf(stderr, "[gs] PS2_GIF_CHECK: raw PATH1 packet of %u qwords parsed differently (%llu of %llu packets)\n",
                s->len, (unsigned long long)chk_bad, (unsigned long long)chk_packets);
    if ((chk_packets & 0xFFFFF) == 0)
        fprintf(stderr, "[gs] PS2_GIF_CHECK: %llu raw PATH1 packets checked, %llu differ\n", (unsigned long long)chk_packets,
                (unsigned long long)chk_bad);
}

static DWORD WINAPI gs_thread_main(LPVOID arg) {
    (void)arg;
    uint32_t rd = 0, rd_stored = 0;
    for (;;) {
        uint32_t wr = atomic_load_explicit(&q_wr, memory_order_acquire);
        if (wr == rd) {
            for (int i = 0; i < SPINS && (wr = atomic_load_explicit(&q_wr, memory_order_acquire)) == rd; i++) _mm_pause();
            if (wr == rd) {
                /* nothing more for a while: let the workers draw what has been recorded. Not at
                 * every catch-up: the EE publishes every primitive, and a stream of tiny batches
                 * costs more (each submit waits for the previous batch) than it gains. */
                gs_draw_kick();
                if ((wr = atomic_load_explicit(&q_wr, memory_order_acquire)) != rd) continue;
                atomic_store_explicit(&gs_sleeping, 1, memory_order_seq_cst);
                if ((wr = atomic_load_explicit(&q_wr, memory_order_seq_cst)) == rd)
                    WaitOnAddress((volatile VOID*)&q_wr, &rd, sizeof rd, INFINITE);
                atomic_store_explicit(&gs_sleeping, 0, memory_order_relaxed);
                continue;
            }
        }
        uint64_t t0 = __rdtsc();
        while (rd != wr) {
            const slot* s = &q[rd & Q_MASK];
            switch (s->kind) {
            case K_SKIP:
                rd += Q_SLOTS - (rd & Q_MASK);
                break;
            case K_IMAGE:
                gs_exec_image_write(s + 1, s->len);
                rd += 1 + (s->len + 15) / 16;
                break;
            case K_SYNC:
                gs_draw_sync_why(GS_SYNC_EE);
                rd++;
                break;
            case K_VSYNC:
                vblank_picture(s);
                rd += 1 + GS_PRIV_SNAPSHOT * 8 / 16;
                atomic_store_explicit(&q_rd, rd, memory_order_release);
                break;
            case K_GIF:                                   /* (pc-fps2) a raw PATH1 packet */
                if (s->v) gif_check_packet(s);
                gifp_packet_run((const uint8_t*)(s + 1), s->len, exec_reg, gs_exec_image_write);
                rd += 1 + s->len;
                break;
            default:
                if (s->kind < 0x64) gs_reg_mirror[s->kind] = s->v;   /* (pc-fps2: kept where registers execute) */
                gs_exec_write_reg(s->kind, s->v);
                rd++;
                break;
            }
            if (rd - rd_stored >= 1024) { rd_stored = rd; atomic_store_explicit(&q_rd, rd, memory_order_release); }   /* free space */
        }
        perf_state.gs_busy += __rdtsc() - t0;                 /* only this thread writes it */
        atomic_store_explicit(&q_rd, rd, memory_order_seq_cst);
        if (atomic_load_explicit(&ee_waiting, memory_order_seq_cst)) {
            WakeByAddressAll((PVOID)&q_rd);
            WakeByAddressAll((PVOID)&vsync_done);
        }
    }
    return 0;
}

void gs_thread_start(int pixel_workers, gs_present_fn fn) {
    if (async_on) return;
    GS_INIT();                                     /* VRAM self-checks before anyone else draws */
    q = VirtualAlloc(NULL, Q_SLOTS * sizeof(slot), MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!q) return;
    present = fn;
    gs_draw_set_workers(pixel_workers);
    thread = CreateThread(NULL, 0, gs_thread_main, NULL, 0, NULL);
    if (!thread) { VirtualFree(q, 0, MEM_RELEASE); q = NULL; return; }
    SetThreadPriority(thread, THREAD_PRIORITY_ABOVE_NORMAL);
    async_on = 1;
}
