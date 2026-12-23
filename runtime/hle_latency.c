/* The game's own buffered frame (less-lag's "frame index"), chosen by SSBU_FRAME_INDEX.
 *
 * Idea from the community's Skyline mods that cut the game's offline delay: "less-lag" (Bluejay's
 * ssbusync, archived at github.com/The-Braxeo/ssbu-less-lag) and its successor in
 * project-ultelier/smash-ultelier's sync-guest, used by saad-script's ssbu-online-deluxe (AGPL-3.0).
 * Reimplemented here from what their hook does; no code taken.
 *
 * FUN 0x710386b0c0 (13.0.4: 0x710386ab10) picks the window texture the game's renderer draws the
 * frame into: entry (count + 2) % 3 of a ring of three at this+0xa0 (count at ring+0x30, entries
 * 0x20 bytes apart from ring+0x50), the instruction `add w9, w9, #2` at +0x3c. ssbusync's inline
 * hook there ("index mode") makes it + 1 ("one behind") or + 0 ("immediate"); vanilla is + 2 ("two
 * behind"). Here the wrap shifts the count the function reads for the time of the call and puts it
 * back after: the function itself only reads it.
 *
 * SSBU_FRAME_INDEX=1 (or unset): one behind, the default since 2026-11-11 - measured with
 * tools/latency_trace.py (Direct3D 11, same fight, 3 presses), a press reaches the screen 65 ms after
 * the game reads it instead of 82 (one frame less), the pictures the same, only a frame sooner;
 * 2: the game's own; 0: immediate (measured slower: 108 ms, the GPU waits on the texture it shows). */
#include <stdio.h>
#include <stdlib.h>

#include "host.h"

static int frame_index_shift(void) {
    static int v = -1;
    if (v < 0) {
        const char *e = getenv("SSBU_FRAME_INDEX");
        int n = e && *e ? atoi(e) : 1;
        if (n < 0 || n > 2) n = 1;
        v = 2 - n;   /* (how far the count is moved back: the game adds 2) */
        if (v) fprintf(stderr, "[latency] frame index: %d behind (the game's own: 2)\n", n);
    }
    return v;
}

/* (SSBU_LAT_TRACE, ipc_vi.c's Q lines) the ring entry the game draws its last frame into, -1 not known: with the window
 * buffer queued beside it, the two must keep one offset for good (buffers handed out in turn: ipc_vi.c vi_last_dq) */
volatile int lat_draw_entry = -1;

/* signature: 16 words, sha256 e5a536ff7e787dcd */
HLE_WRAP(710386b0c0) {
    int shift = frame_index_shift();
    u64 ring = shift ? ld64(c->x[0] + 0xa0) : 0;
    if (!ring) { f_710386b0c0_orig(c); return; }
    u32 count = ld32(ring + 0x30);
    lat_draw_entry = (int)((count + 2 - (u32)shift) % 3);
    st32(ring + 0x30, count + 3 - (u32)shift);   /* ((count + 3 - shift + 2) % 3 = (count + 2 - shift) % 3) */
    f_710386b0c0_orig(c);
    if (ld32(ring + 0x30) == count + 3 - (u32)shift) st32(ring + 0x30, count);
}

/* ---- Each picture recorded after its pass's logic frame (on; SSBU_DRAW_LATE=0 turns it off) ---------------------
 * A pass of the game's main loop (FUN 0x7103747820) poses the models (the first job of preparation list A, FUN
 * 0x71003ab590), records the picture's command lists - the job 0x710374f600, kicked at 0x710374bb04, and the render
 * list's jobs, kicked at 0x710374c684 - and runs its logic frame after them (0x710374cbd4): the picture shows the logic
 * frame of the pass before. Here the posing and the two kicks wait until the logic frame is done, so the picture shows
 * this pass's own: one frame less from a press to the screen. The logic frames and the posings keep their order (one of
 * each, in turn), so the game itself runs the same.
 * The posing is left out of list A by its entry in the job's method table (a function that only returns stands there
 * instead), and must run once a pass: twice, and the second one finds nothing left to draw. The table is switched at the
 * first kick of a pass, where list A has been waited for, and holds for the next pass; so the entry itself says whether
 * this pass's posing is still to be done, also after a rollback's load. In a pass that runs no logic frame or several,
 * everything is done at the first kick, in the game's own order. Only in a fight, and not with frame_rate above 60 or
 * run-ahead (not tried there).
 * The idea is "render opts" of Bluejay's ssbusync ("less-lag"); written anew from the order of the calls, no code taken. */
#define LATE_STEPS 0x710523d000ull   /* the logic frames this pass runs */
#define LATE_LIST_A 0x7105333120ull  /* preparation list A's first job */
#define LATE_POSE 0x71003ab590ull    /* its function: the models posed */
#define LATE_ENTRY 0x7104f633d0ull   /* that function's place in the job's method table */
#define LATE_NOTHING 0x71003ab850ull /* a function that only returns */
#define LATE_QUEUES 0x7105333f58ull  /* the job queues, by a group's number */
int game_fight_on(void);                    /* (hle_fight_test.c) */
int display_runahead(void);                 /* (gpu_display.c) */
extern volatile LONG rt_refresh_mult;       /* (kernel.c) */
void rb_guest_writing(void *p, u64 n);      /* (hle_rb_state.c) */
static struct { u64 x0, x1, x2, x3, lr, ctx; } late_kick[32];
static int late_n, late_first;   /* (late_first: the first one is 0x710374f600's, waited for) */
static int late_on(void) {
    static int v = -1;
    if (v < 0) {
        const char *e = getenv("SSBU_DRAW_LATE");
        v = !(e && *e == '0');
        if (v && ld64(LATE_ENTRY) != LATE_POSE) { v = 0; fprintf(stderr, "[latency] SSBU_DRAW_LATE: not this game's build, left off\n"); }
        if (v) fprintf(stderr, "[latency] in a fight each picture is recorded after its pass's logic frame (SSBU_DRAW_LATE=0: as before)\n");
    }
    return v;
}
static void late_pose(Cpu *c) {
    u64 job = ld64(LATE_LIST_A);
    if (!job || ld64(job) + 16 != LATE_ENTRY) return;
    c->x[0] = job;
    rt_call(c, LATE_POSE);
}
/* (hle_rb_wraps.c, before a kick) 1: kept for draw_late_run */
int draw_late_kick(Cpu *c) {
    u64 lr = c->x[30];
    if (lr != 0x710374bb08ull && lr != 0x710374c688ull) return 0;
    if (!late_on()) return 0;
    if (lr == 0x710374bb08ull) {
        int to_pose = ld64(LATE_ENTRY) == LATE_NOTHING, next = game_fight_on() && rt_refresh_mult <= 1 && !display_runahead();
        if (next != to_pose) { rb_guest_writing(G2W(LATE_ENTRY, 8), 8); st64(LATE_ENTRY, next ? LATE_NOTHING : LATE_POSE); }
        late_n = 0;
        late_first = to_pose && ld32(LATE_STEPS) == 1;
        if (to_pose && !late_first) {
            u64 keep[31];
            for (int i = 0; i < 31; i++) keep[i] = c->x[i];
            late_pose(c);
            for (int i = 0; i < 31; i++) c->x[i] = keep[i];
        }
    }
    if (!late_first || late_n >= 32) return 0;
    late_kick[late_n].x0 = c->x[0]; late_kick[late_n].x1 = c->x[1]; late_kick[late_n].x2 = c->x[2]; late_kick[late_n].x3 = c->x[3];
    late_kick[late_n].lr = lr;
    late_kick[late_n].ctx = late_n ? 0 : ld64(c->x[0] + 24);
    late_n++;
    return 1;
}
/* (hle_rb_wraps.c, after a logic step's walk of the task tree, FUN 0x7103725030; kick: the kick itself) */
void draw_late_run(Cpu *c, u64 lr, void (*kick)(Cpu *)) {
    if (!late_n || lr != 0x710374cbd8ull) return;
    u64 keep[31];
    for (int i = 0; i < 31; i++) keep[i] = c->x[i];
    int n = late_n; late_n = 0; late_first = 0;
    u64 sp = c->sp, group = sp - 0x80;
    late_pose(c);
    /* (the first job's group lay in the main loop's frame, in a place it has used for something else since: a new one) */
    c->sp = group;
    for (int i = 0; i < 0x80; i += 8) st64(group + i, 0);
    st64(group + 24, late_kick[0].ctx);
    late_kick[0].x0 = group;
    for (int i = 0; i < n; i++) {
        c->x[0] = late_kick[i].x0; c->x[1] = late_kick[i].x1; c->x[2] = late_kick[i].x2; c->x[3] = late_kick[i].x3;
        c->x[30] = late_kick[i].lr;   /* (rollback leaves some out by where they are kicked from) */
        kick(c);
        if (i == 0 && (i32)ld32(group + 16) >= 1) {   /* (the game waits for this one before it goes on) */
            c->x[0] = ld32(ld64(LATE_QUEUES + 8ull * ld32(group + 20)) + 16); c->x[1] = group + 16;
            rt_call(c, 0x710354ccd0ull);
        }
    }
    c->sp = sp;
    for (int i = 0; i < 31; i++) c->x[i] = keep[i];
}
