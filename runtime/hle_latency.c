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
 * 0x71003ab590), takes over the cameras (0x710374b6a0), updates the effects (0x710374b89c), records the picture's command
 * lists - the effects' job 0x710374db00, kicked at 0x710374bad4, the job 0x710374f600, kicked at 0x710374bb04, and the
 * render list's jobs, kicked at 0x710374c684 - and runs its logic frame after them (0x710374cbd4): the picture shows the
 * logic frame of the pass before. Here all of that waits until the logic frame is done, so the picture shows this pass's
 * own: one frame less from a press to the screen. It keeps its order, once a pass, and a logic frame and a posing still
 * take turns, so the game itself runs the same. The pictures are the game's own, each one sooner. All of it has to move
 * together: with the cameras or the effects left behind, those are a frame older than the characters, and at frame_rate
 * 120 / 240 they take turns moving, a jitter.
 * Not moved, so a frame behind the rest: the name tags, the timer and the damage (the UI's own job), and pictures of the
 * fight within the picture, as on Pokemon Stadium 2's screen.
 * The posing is left out of list A by its entry in the job's method table (a function that only returns stands there
 * instead), and must run once a pass: twice, and the second one finds nothing left to draw. The table is switched at the
 * first kick of a pass, where list A has been waited for, and holds for the next pass; so the entry itself says whether
 * this pass's posing is still to be done, also after a rollback's load. In a pass that runs no logic frame (frame_rate
 * above 60) or several, what the table left out is done at the first kick, in the game's own order. Only in a fight, and
 * not with run-ahead (not tried there).
 * The idea is "render opts" of Bluejay's ssbusync ("less-lag"); written anew from the order of the calls, no code taken. */
#define LATE_STEPS 0x710523d000ull   /* the logic frames this pass runs */
#define LATE_LIST_A 0x7105333120ull  /* preparation list A's first job */
#define LATE_POSE 0x71003ab590ull    /* its function: the models posed */
#define LATE_ENTRY 0x7104f633d0ull   /* that function's place in the job's method table */
#define LATE_NOTHING 0x71003ab850ull /* a function that only returns */
#define LATE_QUEUES 0x7105333f58ull  /* the job queues, by a group's number */
#define LATE_EFFECTS 0x7105334920ull       /* the effects' system */
#define EFFECTS_SOFT 0x194bbull            /* in it: 1 if this logic frame wants soft smoke */
#define LATE_EFFECT_LIST 0x7105334af8ull   /* the effects there are, a list */
#define LATE_CAMERAS 0x7105337ce8ull       /* the pictures' cameras and what the shaders read of them */
#define LATE_EFFECT_LAYERS 0x7105334aecull /* the layers they are in, gathered by their updates */
int game_fight_on(void);                    /* (hle_fight_test.c) */
int display_runahead(void);                 /* (gpu_display.c) */
void rb_guest_writing(void *p, u64 n);      /* (hle_rb_state.c) */
static struct { u64 x0, x1, x2, x3, lr, ctx; } late_kick[32];
static int late_n, late_now;   /* (late_now: this pass's posing and pictures wait for its logic frame) */
static u64 late_draws;         /* (the effects' system, for the call left out; 0: none) */
static int late_ready;         /* (the call that puts it all where the graphics card reads it was left out) */
static u8 late_soft;           /* (EFFECTS_SOFT as this pass's list A saw it: it switched the soft smoke's layers by it) */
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
static int late_to_pose(void) { return ld64(LATE_ENTRY) == LATE_NOTHING; }   /* (list A left the posing of this pass out) */
/* (hle_rb_wraps.c, the pictures' cameras taken over from the game's, what the shaders read of them made and put where the
 * graphics card reads it) 1: left for late_camera and draw_late_run */
int draw_late_camera(Cpu *c) {
    u64 lr = c->x[30];
    if (lr == 0x710374bb90ull) return late_ready = late_now && late_n;
    return (lr == 0x710374b6b4ull || lr == 0x710374b6bcull) && late_on() && late_to_pose() && ld32(LATE_STEPS) == 1;
}
/* (hle_rb_wraps.c, an effect's update) 1: left for late_prepare */
int draw_late_effect(Cpu *c) { return c->x[30] == 0x710374ba58ull && late_on() && late_to_pose(); }
static float ldf(u64 at) { u32 v = ld32(at); float f; memcpy(&f, &v, 4); return f; }
static void late_st8(u64 at, u8 v) { rb_guest_writing(G2W(at, 1), 1); st8(at, v); }
static void late_st32(u64 at, u32 v) { rb_guest_writing(G2W(at, 4), 4); st32(at, v); }
/* The effects' pictures put into the frame's, without the end of it that takes EFFECTS_SOFT back */
static void late_attach(Cpu *c, u64 draws) {
    u8 soft = ld8(draws + EFFECTS_SOFT);
    c->x[0] = draws; rt_call(c, 0x710355baf0ull);
    late_st8(draws + EFFECTS_SOFT, soft);
}
/* (hle_rb_wraps.c, the effects' pictures put into the frame's) 1: left for draw_late_run, after the job that records them */
int draw_late_effects(Cpu *c) {
    if (c->x[30] != 0x710374c5acull) return 0;
    if (late_now && late_n) {
        late_draws = c->x[0];
        late_st8(late_draws + EFFECTS_SOFT, 0);   /* (it ends with this; the logic frame says it anew) */
        return 1;
    }
    if (!late_on() || !late_to_pose() || ld32(LATE_STEPS)) return 0;
    /* (frame_rate 120 / 240, a pass without a logic frame: nothing would say it anew, and the next picture's smoke be hard) */
    u64 keep[31], draws = c->x[0];
    for (int i = 0; i < 31; i++) keep[i] = c->x[i];
    late_attach(c, draws);
    for (int i = 0; i < 31; i++) c->x[i] = keep[i];
    return 1;
}
/* What a pass that waited left out first: its cameras, as the main loop does it (0x710374b6a0 to 0x710374b6b8), and the
 * effects' copy of the first one, with the colour they are lit with (0x710374b8f8 to 0x710374ba08) */
static void late_camera(Cpu *c) {
    u64 all = ld64(LATE_CAMERAS), views = ld64(all + 1168), cam = ld64(views + 216) ? ld64(views + 224) : 0x7105334060ull;
    c->x[0] = all; rt_call(c, 0x710361d5f0ull);
    c->x[0] = all; rt_call(c, 0x7103618c80ull);
    for (u32 i = 0; i < 16; i++) late_st32(0x7105334a30ull + 4 * i, i % 4 == 3 ? 0 : ld32(cam + 464 + 4 * i));
    if (!ld32(cam + 336)) {   /* (seen in perspective: the picture's half height a unit away) */
        float angle = ldf(cam + 352) * -0.5f + ldf(c->sp + 92), t;
        c->v[0] = (V128){0};
        memcpy(&c->v[0], &angle, 4); rt_call(c, 0x71039c2700ull); memcpy(&t, &c->v[0], 4);
        if (t != 0) { t = ldf(c->sp + 88) / t; u32 bits; memcpy(&bits, &t, 4); late_st32(0x7105230308ull, bits); }
    }
    u64 light = ld64(0x7105334948ull);
    light = ld8(light + 4965) ? light + 4704 : 0x71052301b0ull;
    int lit = ld32(light + 112) == 1;
    for (u32 i = 0; i < 3; i++) late_st32(0x71052302f0ull + 4 * i, lit ? ld32(light + 64 + 4 * i) : 0x3f800000);
}
/* What a pass left out: the models posed, then the effects updated (they hang on the models' bones), as the main loop
 * does it (0x710374b89c to 0x710374ba60) */
static void late_prepare(Cpu *c) {
    u64 job = ld64(LATE_LIST_A), effects = ld64(ld64(LATE_EFFECTS));
    if (job && ld64(job) + 16 == LATE_ENTRY) { c->x[0] = job; rt_call(c, LATE_POSE); }
    if (!effects) return;
    c->x[0] = effects + 0x19498; rt_call(c, 0x71039c19c0ull);   /* (its lock) */
    late_st8(effects + EFFECTS_SOFT - 1, late_soft ^ 1);
    u32 speed = ld32(0x7105230178ull);
    late_st32(0x710523030cull, speed);
    late_st32(ld64(0x7105336db8ull) + 324, speed);
    late_st32(LATE_EFFECT_LAYERS, 0);
    int all = ld8(effects + 0x194c1);   /* (else only those that move while the game stands) */
    for (u64 e = ld64(LATE_EFFECT_LIST); e; e = ld64(e + 64))
        if (ld32(e + 4) && !ld8(e + 728) && (all || ld8(e + 11) == 2)) { c->x[0] = e; rt_call(c, 0x710356dd50ull); }
    c->x[0] = effects + 0x19498; rt_call(c, 0x71039c19d0ull);
}
/* (hle_rb_wraps.c, before a kick) 1: kept for draw_late_run */
int draw_late_kick(Cpu *c) {
    u64 lr = c->x[30];
    int first = lr == 0x710374baa8ull, own = lr == 0x710374bad8ull || lr == 0x710374bb08ull;   /* (own: a group of its own, waited for) */
    if (!first && !own && lr != 0x710374c688ull) return 0;
    if (!late_on()) return 0;
    if (first) {
        int to_pose = late_to_pose(), next = game_fight_on() && !display_runahead();
        if (next != to_pose) { rb_guest_writing(G2W(LATE_ENTRY, 8), 8); st64(LATE_ENTRY, next ? LATE_NOTHING : LATE_POSE); }
        u64 effects = ld64(ld64(LATE_EFFECTS));
        late_soft = effects ? ld8(effects + EFFECTS_SOFT) : 0;
        late_n = 0;
        late_now = to_pose && ld32(LATE_STEPS) == 1;
        if (to_pose && !late_now) {
            u64 keep[31];
            for (int i = 0; i < 31; i++) keep[i] = c->x[i];
            late_prepare(c);
            for (int i = 0; i < 31; i++) c->x[i] = keep[i];
        }
        return 0;
    }
    if (!late_now || late_n >= 32) return 0;
    late_kick[late_n].x0 = c->x[0]; late_kick[late_n].x1 = c->x[1]; late_kick[late_n].x2 = c->x[2]; late_kick[late_n].x3 = c->x[3];
    late_kick[late_n].lr = lr;
    late_kick[late_n].ctx = own ? ld64(c->x[0] + 24) : 0;
    late_n++;
    return 1;
}
/* (hle_rb_wraps.c, after a logic step's walk of the task tree, FUN 0x7103725030; kick: the kick itself) */
void draw_late_run(Cpu *c, u64 lr, void (*kick)(Cpu *)) {
    if (!late_n || lr != 0x710374cbd8ull) return;
    u64 keep[31];
    for (int i = 0; i < 31; i++) keep[i] = c->x[i];
    int n = late_n, own = 0; late_n = 0; late_now = 0;
    u64 draws = late_draws; late_draws = 0;
    u64 sp = c->sp;
    late_camera(c);
    late_prepare(c);
    /* (the first two jobs' groups lay in the main loop's frame, in a place it has used for something else since: new ones) */
    while (own < n && late_kick[own].lr != 0x710374c688ull) own++;
    c->sp = sp - 0x80 * (u64)(own + 1);
    for (int i = 0; i < n; i++) {
        if (i < own) {
            u64 group = sp - 0x80 * (u64)(i + 1);
            for (int k = 0; k < 0x80; k += 8) st64(group + k, 0);
            st64(group + 24, late_kick[i].ctx);
            late_kick[i].x0 = group;
        }
        c->x[0] = late_kick[i].x0; c->x[1] = late_kick[i].x1; c->x[2] = late_kick[i].x2; c->x[3] = late_kick[i].x3;
        c->x[30] = late_kick[i].lr;   /* (rollback leaves some out by where they are kicked from) */
        kick(c);
        if (i != own - 1) continue;
        for (int k = 0; k < own; k++) {   /* (the game waits for these before it goes on) */
            u64 group = late_kick[k].x0;
            if ((i32)ld32(group + 16) < 1) continue;
            c->x[0] = ld32(ld64(LATE_QUEUES + 8ull * ld32(group + 20)) + 16); c->x[1] = group + 16;
            rt_call(c, 0x710354ccd0ull);
        }
        if (late_ready) { late_ready = 0; c->x[0] = ld64(LATE_CAMERAS); rt_call(c, 0x7103619130ull); }
        if (draws) late_attach(c, draws);   /* (the next pass's list A still asks for it) */
    }
    c->sp = sp;
    for (int i = 0; i < 31; i++) c->x[i] = keep[i];
}
