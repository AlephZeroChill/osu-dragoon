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
#include "same_pass.h"
#include "dragoon_run.h"

static SamePass same;   /* (SSBU_SAME_PASS, below) */
static int frame_index_shift(void) {
    static int v = -1;
    if (v < 0) {
        const char *e = getenv("SSBU_FRAME_INDEX");
        int n = e && *e ? atoi(e) : 1;
        if (n < 0 || n > 2) n = 1;
        v = 2 - n;   /* (how far the count is moved back: the game adds 2) */
        if (v) fprintf(stderr, "[latency] frame index: %d behind (the game's own: 2)\n", n);
    }
    return v + same.now;   /* (`now` only while v is 1. What this pass draws, the next one gives right behind the buffer it queues) */
}

/* (SSBU_LAT_TRACE, ipc_vi.c's Q lines) the ring entry the game draws its last frame into, -1 not known: with the window
 * buffer queued beside it, the two must keep one offset for good (buffers handed out in turn: ipc_vi.c vi_last_dq) */
volatile int lat_draw_entry = -1;

static struct { u64 ring; u32 count, shifted; } lat_idx_saved;
static void lat_idx_post(Cpu *c, u64 user) {
    (void)c; (void)user;
    if (ld32(lat_idx_saved.ring + 0x30) == lat_idx_saved.shifted) st32(lat_idx_saved.ring + 0x30, lat_idx_saved.count);
}

/* signature: 16 words, sha256 e5a536ff7e787dcd */
HLE_WRAP(710386b0c0) {
    int shift = frame_index_shift();
    u64 ring = shift ? ld64(c->x[0] + 0xa0) : 0;
    if (!ring) { WRAPPED_LAST(c, 710386b0c0); return; }
    u32 count = ld32(ring + 0x30);
    u32 shifted = count + 3 - (u32)shift;
    lat_draw_entry = (int)((count + 2 - (u32)shift) % 3);
    st32(ring + 0x30, shifted);   /* ((count + 3 - shift + 2) % 3 = (count + 2 - shift) % 3) */
    lat_idx_saved.ring = ring; lat_idx_saved.count = count; lat_idx_saved.shifted = shifted;
    dragoon_hook_after(c, lat_idx_post, 0);
    WRAPPED_LAST(c, 710386b0c0);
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
 * Everything else that the main loop gets ready for the picture hangs on the logic frame too, and was a frame behind the
 * rest until 2026-12-29: see "The rest of the picture" below. Only with Dragoon: recompiled code cannot be made to go on
 * elsewhere, so there the name tags, the timer, the damage, new effects, the bubble round a fighter off screen, a stage's
 * flare on a hard hit and pictures of the fight within the picture (Pokemon Stadium 2's screen) are still a frame behind.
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
void rb_guest_writing(void *p, u64 n);      /* (hle_rb_state.c) */
static struct { u64 x0, x1, x2, x3, lr, ctx; } late_kick[32];
static int late_n, late_now;   /* (late_now: this pass's posing and pictures wait for its logic frame) */
static u64 late_draws;         /* (the effects' system, for the call left out; 0: none) */
static int late_ready;         /* (the call that puts it all where the graphics card reads it was left out) */
static u8 late_soft;           /* (EFFECTS_SOFT as this pass's list A saw it: it switched the soft smoke's layers by it) */
/* (a job in one of the main loop's lists: the next one, and whether it is to run - 0: yes; 1: passed over, such as one of a scene
 * that is not ready; 2: its owner has gone, and the main loop deletes it when it next comes by. What it points to is gone) */
#define JOB_NEXT 0x48
#define JOB_STATE 0x70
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
int draw_late_to_pose(void) { return late_on() && late_to_pose(); }
static float ldf(u64 at) { u32 v = ld32(at); float f; memcpy(&f, &v, 4); return f; }
static void late_st8(u64 at, u8 v) { rb_guest_writing(G2W(at, 1), 1); st8(at, v); }
static void late_st32(u64 at, u32 v) { rb_guest_writing(G2W(at, 4), 4); st32(at, v); }
/* This pass waits for its logic frame, seen before its first kick */
static int late_pass(void) { return late_on() && late_to_pose() && ld32(LATE_STEPS) == 1; }

/* ---- The rest of the picture (Dragoon) ---------------------------------------------------------------------------------
 * What else the main loop does with a logic frame's results between that frame and the picture, in its order (addresses of
 * 13.0.5's main, read there; what each is for was found by leaving it out and comparing the pictures):
 *   at the end of the pass   the effects get older (LATE_AGE): a new one, such as a hit's sparks, has no particles before
 *   at the safe point        the HUD's step is kicked (LATE_HUD_JOBS): name tags, damage, the timer
 *   LATE_SETUP               which of the picture's layers and nodes are shown (the bubble round a fighter off screen, the
 *                            HUD's own layers), lights; in the middle of it a wait for the last picture's recording
 *   behind the cameras       the picture's nodes and views begin their commands, then the scene's own step (LATE_SCENE: a
 *                            stage that flares up when somebody is hit hard)
 *   0x710374baa4             the job that draws the HUD's layouts; 0x710374c228 the layers that are shown only while they
 *                            have layouts, and LATE_LAYER for each layer, which ends its commands
 * All of it was done before the logic frame, so it showed the frame before. Now it is left out there and done once the
 * logic frame is over, by the game's own code and in the same order; and what belongs to the end of this pass and the start
 * of the next one is left out there in turn. The main loop's code between two addresses runs on its own stack frame:
 * late_part ends where x30 points. LATE_SETUP needs three registers, the others none.
 * Checked picture by picture against SSBU_DRAW_LATE=0 on fights that repeat: docs/TESTING-RUNS.md. */
#define LATE_WHOLE 1
#define LATE_AGE 0x710374cdf8ull          /* to LATE_AGE_END; the effects' lock is taken before and given back behind it */
#define LATE_AGE_END 0x710374ce90ull
#define LATE_HUD_JOBS 0x7105333198ull     /* the list's first job */
#define LATE_HUD_DONE 0x7105333160ull     /* what the main loop waits on for them */
#define LATE_RUN_JOB 0x71035487f0ull      /* what a worker calls for each job of such a list */
#define LATE_SETUP 0x710374a3ecull
#define LATE_SETUP_WAIT 0x710374a4ecull   /* the wait for the last picture's recording, which still reads what the logic changes */
#define LATE_SETUP_WAITED 0x710374a50cull
#define LATE_SETUP_END 0x710374b6a0ull
#define LATE_SETUP_X21 0x7105338018ull    /* pointers to what it has in x21 and x22 */
#define LATE_SETUP_X22 0x71053375a8ull
#define LATE_SETUP_X28 0x710439bbd3ull    /* what it leaves in x28 */
#define LATE_SCENE 0x710374b6d8ull
#define LATE_SCENE_CALLS 0x710374b6e0ull  /* (before that it only loads what it needs from the stack) */
#define LATE_SCENE_END 0x710374b710ull
#define LATE_HUD 0x710593ba90ull
#define LATE_LAYER 0x7103785da0ull        /* (HUD, layer, {-, node, -, -}, whether there is a screen) */
#define NODE_TO_SHOW 0xf0                 /* u8: whether a node of the picture is shown from its next begin on */
#define NODE_SHOWN 0xf1
static int late_setup_left;      /* (this pass has left LATE_SETUP out) */
static u64 late_nodes;           /* (the picture whose nodes are still to begin; 0: none) */
static int late_aged, late_hud_moved;   /* (done already, so the end of this pass and the next safe point leave them out) */
static int late_running;         /* (the main loop's code runs from draw_late_run) */
static struct { u64 layer, node[4], screen; } late_layer[16];
static int late_layers;

static void late_wait(Cpu *c, u64 group) {   /* (group: how many are left, then their queue's number) */
    if ((i32)ld32(group) < 1) return;
    c->x[0] = ld32(ld64(LATE_QUEUES + 8ull * ld32(group + 4)) + 16); c->x[1] = group;
    rt_call(c, 0x710354ccd0ull);
}
static void late_part(Cpu *c, u64 from, u64 to) {
    c->x[30] = to;
    dragoon_enter(from)(c);
}
/* (hooks in the main loop's code, latency_install. They only look and choose where it goes on) */
static void at_setup(Cpu *c, u64 arg) {
    (void)arg;
    if (late_running || !late_pass()) return;
    late_setup_left = 1;
    c->pc = LATE_SETUP_WAIT;
}
static void at_setup_waited(Cpu *c, u64 arg) {
    (void)arg;
    if (late_running || !late_setup_left) return;
    c->x[28] = LATE_SETUP_X28;
    c->pc = LATE_SETUP_END;
}
static void at_scene_calls(Cpu *c, u64 arg) { (void)arg; if (!late_running && late_setup_left) c->pc = LATE_SCENE_END; }
static void at_age(Cpu *c, u64 arg) {
    (void)arg;
    if (late_running || !late_aged) return;
    late_aged = 0;
    c->pc = LATE_AGE_END;
}
/* (hle_fs.c, when the game mounts its files: its code is there, and no fight is yet) */
void latency_install(void) {
    if (!late_on()) return;
    rt_inline_native(LATE_SETUP, at_setup, 0);
    rt_inline_native(LATE_SETUP_WAITED, at_setup_waited, 0);
    rt_inline_native(LATE_SCENE_CALLS, at_scene_calls, 0);
    rt_inline_native(LATE_AGE, at_age, 0);
}
/* (hle_rb_wraps.c, before the kick at the safe point, so before a save or a load too) 1: the pass before kicked it already */
int draw_late_safe_point(void) {
    int moved = late_hud_moved;
    late_n = late_now = late_ready = late_layers = 0;
    late_draws = late_nodes = 0;
    late_setup_left = late_aged = late_hud_moved = 0;
    return moved;
}
/* (hle_rb_wraps.c, before LATE_LAYER) 1: kept for draw_late_run */
int draw_late_layer(Cpu *c) {
    u64 lr = c->x[30];
    if (!LATE_WHOLE || !late_now || !late_n || lr < 0x710374c300ull || lr > 0x710374c59cull || late_layers >= 16) return 0;
    late_layer[late_layers].layer = c->x[1];
    for (int k = 0; k < 4; k++) late_layer[late_layers].node[k] = ld64(c->x[2] + 8 * (u64)k);
    late_layer[late_layers++].screen = c->x[3];
    return 1;
}
/* scratch: 0x20 bytes on the guest's stack */
static void late_hud_drawn(Cpu *c, u64 scratch) {
    /* (a layer that is shown only while it has layouts: a pointer to a number that is still `id` while the node is there,
     * `id`, the node, and in the HUD where the layer's list of layouts begins and ends) */
    static const struct { u64 alive, id, node, layouts; } SOMETIMES[] = {
        {0x710593b790ull, 0x710593b798ull, 0x710593b788ull, 0x48}, {0x710593b870ull, 0x710593b878ull, 0x710593b868ull, 0xf0}};
    u64 hud = ld64(LATE_HUD);
    hud = hud ? ld64(hud) : 0;
    if (!hud) { late_layers = 0; return; }
    for (u32 i = 0; i < sizeof SOMETIMES / sizeof *SOMETIMES; i++) {
        u64 alive = ld64(SOMETIMES[i].alive), node = ld64(SOMETIMES[i].node), at = hud + SOMETIMES[i].layouts;
        if (!alive || ld64(alive) != ld64(SOMETIMES[i].id)) continue;
        int has = ld64(at) != ld64(at + 8);
        if ((ld8(node + NODE_SHOWN) != 0) != has) late_st8(node + NODE_TO_SHOW, (u8)has);
    }
    for (int i = 0; i < late_layers; i++) {
        for (int k = 0; k < 4; k++) st64(scratch + 8 * (u64)k, late_layer[i].node[k]);
        c->x[0] = hud; c->x[1] = late_layer[i].layer; c->x[2] = scratch; c->x[3] = late_layer[i].screen;
        rt_call(c, LATE_LAYER);
    }
    late_layers = 0;
}

/* (hle_rb_wraps.c, the pictures' cameras taken over from the game's, what the shaders read of them made and put where the
 * graphics card reads it; the picture's nodes and views begun) 1: left for draw_late_run */
int draw_late_camera(Cpu *c) {
    u64 lr = c->x[30];
    if (lr == 0x710374bb90ull) return late_ready = late_now && late_n;
    if (LATE_WHOLE && (lr == 0x710374b6d0ull || lr == 0x710374b6d8ull)) {
        if (!late_pass()) return 0;
        if (lr == 0x710374b6d0ull) late_nodes = c->x[0];
        return 1;
    }
    return (lr == 0x710374b6b4ull || lr == 0x710374b6bcull) && late_pass();
}
/* (hle_rb_wraps.c, an effect's update) 1: left for late_prepare */
int draw_late_effect(Cpu *c) { return c->x[30] == 0x710374ba58ull && late_on() && late_to_pose(); }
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
/* What a pass left out: the models posed */
static void late_pose(Cpu *c) {
    for (u64 job = ld64(LATE_LIST_A); job; job = ld64(job + JOB_NEXT))   /* (the logic frame may have been a scene's last one) */
        if (!ld8(job + JOB_STATE) && ld64(job) + 16 == LATE_ENTRY) { c->x[0] = job; rt_call(c, LATE_POSE); }
}
/* Then the effects updated (they hang on the models' bones), as the main loop does it (0x710374b89c to 0x710374ba60) */
static void late_prepare(Cpu *c) {
    u64 effects = ld64(ld64(LATE_EFFECTS));
    if (LATE_WHOLE) late_wait(c, LATE_HUD_DONE);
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
/* (Dragoon) What the main loop does with a logic frame's results from the end of its pass until the next one's cameras. In this
 * order: the logic frame's effects get their first time here, so they are in the same picture, and those that the HUD's step
 * makes are in the next one. */
static void late_after_logic(Cpu *c, void (*kick)(Cpu *)) {
    u64 effects = ld64(ld64(LATE_EFFECTS));
    if (effects) {
        c->x[0] = effects + 0x19498; rt_call(c, 0x71039c19c0ull);   /* (its lock) */
        late_part(c, LATE_AGE, LATE_AGE_END);
        c->x[0] = effects + 0x19498; rt_call(c, 0x71039c19d0ull);
    }
    late_aged = 1;
    for (u64 job = ld64(LATE_HUD_JOBS); job; job = ld64(job + JOB_NEXT)) {   /* (late_prepare waits for them, as the main loop does) */
        if (ld8(job + JOB_STATE)) continue;
        c->x[0] = job + 8; c->x[1] = LATE_RUN_JOB; c->x[2] = ld32(job + 0x68); c->x[3] = ld32(job + 0x6c); c->x[30] = 0;
        kick(c);
    }
    late_hud_moved = 1;
    late_pose(c);
    if (late_setup_left) {
        late_setup_left = 0;
        c->x[21] = ld64(LATE_SETUP_X21); c->x[22] = ld64(LATE_SETUP_X22);
        late_part(c, LATE_SETUP, LATE_SETUP_END);
    }
}
/* (hle_rb_wraps.c, before a kick) 1: kept for draw_late_run */
int draw_late_kick(Cpu *c) {
    u64 lr = c->x[30];
    int first = lr == 0x710374baa8ull, own = lr == 0x710374bad8ull || lr == 0x710374bb08ull;   /* (own: a group of its own, waited for) */
    if (!first && !own && lr != 0x710374c688ull) return 0;
    if (!late_on()) return 0;
    if (first) {
        int to_pose = late_to_pose(), next = game_fight_on();
        if (next != to_pose) { rb_guest_writing(G2W(LATE_ENTRY, 8), 8); st64(LATE_ENTRY, next ? LATE_NOTHING : LATE_POSE); }
        u64 effects = ld64(ld64(LATE_EFFECTS));
        late_soft = effects ? ld8(effects + EFFECTS_SOFT) : 0;
        late_n = late_layers = 0;
        late_now = to_pose && ld32(LATE_STEPS) == 1;
        if (to_pose && !late_now) {
            u64 keep[31];
            for (int i = 0; i < 31; i++) keep[i] = c->x[i];
            late_pose(c);
            late_prepare(c);
            for (int i = 0; i < 31; i++) c->x[i] = keep[i];
        }
        if (!LATE_WHOLE) return 0;   /* (this one draws the HUD's layouts) */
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
    V128 keep_v[8];   /* (what a function keeps for its caller: late_part runs the caller's own code) */
    for (int i = 0; i < 31; i++) keep[i] = c->x[i];
    for (int i = 0; i < 8; i++) keep_v[i] = c->v[8 + i];
    int n = late_n, own = 0; late_n = 0; late_now = 0;
    u64 draws = late_draws; late_draws = 0;
    u64 sp = c->sp;
    late_running = 1;
    late_after_logic(c, kick);
    late_camera(c);
    late_prepare(c);
    if (late_nodes) {
        c->x[0] = late_nodes; late_nodes = 0; rt_call(c, 0x7103864cb0ull);
        c->x[0] = ld64(LATE_CAMERAS); rt_call(c, 0x7103619630ull);
        late_part(c, LATE_SCENE, LATE_SCENE_END);
    }
    late_running = 0;
    /* (the first jobs' groups lay in the main loop's frame, in a place it has used for something else since: new ones; below
     * them room for late_hud_drawn) */
    while (own < n && late_kick[own].lr != 0x710374c688ull) own++;
    c->sp = sp - 0x80 * (u64)(own + 1);
    for (int i = 0; i < n; i++) {
        /* (a job whose owner has gone with the logic frame: see JOB_STATE) */
        if (i >= own && ld8(late_kick[i].x0 - 8 + JOB_STATE)) continue;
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
        for (int k = 0; k < own; k++) late_wait(c, late_kick[k].x0 + 16);   /* (the game waits for these before it goes on) */
        if (late_ready) { late_ready = 0; c->x[0] = ld64(LATE_CAMERAS); rt_call(c, 0x7103619130ull); }
        if (LATE_WHOLE) late_hud_drawn(c, c->sp);
        if (draws) late_attach(c, draws);   /* (the next pass's list A still asks for it) */
    }
    c->sp = sp;
    for (int i = 0; i < 31; i++) c->x[i] = keep[i];
    for (int i = 0; i < 8; i++) c->v[8 + i] = keep_v[i];
}

/* ---- Hidden rollback catch-up frame (ported from Drawcia's Game::HiddenFrame) ------------------------------
 * Runs one unseen catch-up logic frame directly at the safe point (0x710374a0d4): waits for the pass's early
 * jobs, runs the picture-recording wait and the logic frame itself (0x710374c6d4..0x710374cbec), then runs the
 * post-logic state updates that subsequent frames depend on (effect aging, HUD jobs, posing, camera, effects
 * prepare, plus the non-drawing VFX frame step and dead-effect reap from 0x710374db00) without recording or
 * submitting any draw commands. */
#define HIDE_STEPS_DONE       0x710593b460ull
#define HIDE_PASSES           0x710593b4ccull
#define HIDE_PIC_WAIT_END     0x710374a508ull
#define HIDE_LOGIC_START      0x710374c6d4ull
#define HIDE_LOGIC_END        0x710374cbecull
#define HIDE_LOGIC_TASKS      0x260ull
#define HIDE_LOGIC_X28        0x7105339860ull
#define HIDE_VFX_BEGIN        0x71000a58a0ull   /* nn::vfx::System::BeginFrame (flushes pending emitter kills/adds) */
#define HIDE_EFFECTS_REAP     0x710374f178ull   /* dead-effect reap loop at end of 0x710374db00 (unlinks + KillEmitter) */
#define HIDE_EFFECTS_REAP_END 0x710374f3e8ull

void draw_late_hidden_frame(Cpu *c, void (*kick)(Cpu *)) {
    u64 keep[31];
    V128 keep_v[8];
    for (int i = 0; i < 31; i++) keep[i] = c->x[i];
    for (int i = 0; i < 8; i++) keep_v[i] = c->v[8 + i];
    const u64 sp = c->sp;

    static const u64 early_jobs[3] = {0x71053330e8ull, 0x7105333160ull, 0x7105333070ull};
    for (int i = 0; i < 3; i++) late_wait(c, early_jobs[i]);

    late_st32(HIDE_STEPS_DONE, 0);
    late_running = 1;
    c->x[22] = ld64(LATE_SETUP_X22);
    late_part(c, LATE_SETUP_WAIT, HIDE_PIC_WAIT_END);

    c->x[24] = ld64(sp + HIDE_LOGIC_TASKS);
    c->x[26] = 1;
    c->x[28] = HIDE_LOGIC_X28;
    late_part(c, HIDE_LOGIC_START, HIDE_LOGIC_END);

    u64 effects = ld64(ld64(LATE_EFFECTS));
    late_soft = effects ? ld8(effects + EFFECTS_SOFT) : 0;
    late_setup_left = 0;
    late_after_logic(c, kick);
    late_camera(c);
    late_prepare(c);
    /* Mirror the non-GPU effect lifecycle from the skipped 0x710374db00 job: flush deferred emitter
     * kills/adds (nn::vfx::System::BeginFrame), then unlink dead effects (e+0x2d8 != 0) and enqueue
     * their KillEmitter calls so stopped effects (such as shields after rolling away) do not stay
     * frozen on screen on the first visible frame after rollback. */
    if (effects) {
        c->x[0] = effects + 0x19498; rt_call(c, 0x71039c19c0ull);
        u64 vfx = ld64(effects + 0x194d0);
        if (vfx) { c->x[0] = vfx; rt_call(c, HIDE_VFX_BEGIN); }
        c->x[19] = effects + 0x19400;
        late_part(c, HIDE_EFFECTS_REAP, HIDE_EFFECTS_REAP_END);
        c->x[0] = effects + 0x19498; rt_call(c, 0x71039c19d0ull);
    }
    late_aged = 0;
    late_hud_moved = 0;
    late_running = 0;
    late_st32(HIDE_PASSES, ld32(HIDE_PASSES) + 1);

    c->sp = sp;
    for (int i = 0; i < 31; i++) c->x[i] = keep[i];
    for (int i = 0; i < 8; i++) c->v[8 + i] = keep_v[i];
}

/* ---- A picture's commands given in the pass that recorded them (on; SSBU_SAME_PASS=0 turns it off; Dragoon) ----------------
 * The main loop leaves a picture's commands to its workers. At the top of each pass (0x7103749b78) FUN 0x710384fa10 gives the
 * graphics card those that the pass BEFORE the last one recorded, right behind the window buffer just queued, and chooses the
 * last one's for the next time: they need no waiting for by then. In a fight the last one's are given at once: the function
 * waits until they are whole, a fraction of a millisecond, and the picture is on the screen one frame sooner. They are drawn
 * into the buffer just queued, so the frame index is one less, both or neither (same_pass.h). When it stops, one buffer is
 * queued without commands of its own: it still has an old picture, and the one before it stays up instead (vi_picture_given).
 * On a PC so slow that its frames come late because of the wait, it rests for 5 s. Not with run-ahead nor with frame_rate
 * above 60 (not tried there), and only with SSBU_FRAME_INDEX at 1 and SSBU_VI_READY on. */
#define SETS_RECORDED 0x1d18    /* (in the command sets, x0) u8: there has been one */
#define SETS_TO_RECORD 0x1d20   /* u64: which set the next picture's commands go to */
#define SETS_CHOSEN_ANY 0x1d28  /* u8 */
#define SETS_CHOSEN 0x1d30      /* u64: the set to give */
#define SETS_SIZE 0x438         /* (each set) */
#define SETS_LISTS 0x18a0       /* u64, in the first set: its lists of commands still to give */
extern volatile LONG rb_fast, rt_refresh_mult;   /* (kernel.c) */
void vi_picture_giving(void), vi_picture_given(int drawn);   /* (ipc_vi.c) */
int vi_ready_wanted(void);
double display_speed(void);
static u64 same_frame_began;   /* (ns: the safe point's end) */
static int same_rests;
static int same_on(void) {
    static int v = -1;
    if (v < 0) {
        const char *e = getenv("SSBU_SAME_PASS");
        v = LATE_WHOLE && !(e && *e == '0') && frame_index_shift() == 1 && vi_ready_wanted();
        if (v) fprintf(stderr, "[latency] in a fight each picture is drawn in the pass that recorded it (SSBU_SAME_PASS=0: a pass later)\n");
    }
    return v;
}
/* (any thread) Whether the buffer queued last is to wait for its commands: also in the first pass after such ones, whose buffer
 * gets none (it says so at once) */
int same_pass_now(void) { return same.now || same.before; }
/* How many trailing catch-up frames must run the full main loop to be drawn (0 with SAME_PASS, 1 with FRAME_INDEX=1, 2 with 2). */
int draw_late_hide_leave(void) { return same.now ? 0 : frame_index_shift() == 1 ? 1 : 2; }
/* (hle_rb_wraps.c, the safe point's end: saved, loaded, and the wait for the display over) */
void same_pass_safe_point(void) {
    if (!same_on()) return;
    u64 now = rt_now_ns();
    same_pass_next(&same, game_fight_on() && rt_refresh_mult <= 1 && !same_pass_rests(&same, now / 1000000));
    same_frame_began = now;
}
static struct { u64 sets, x1, began; SamePick p; int second; } same_saved;
static void same_pass_post_final(Cpu *c, u64 user) {
    (void)c; (void)user;
    if (same.now || !same_saved.p.drawn) vi_picture_given(same_saved.p.drawn);
    if (!same.now || rb_fast > 0 || display_speed() != 1) return;
    u64 now = rt_now_ns();
    if (now - same_frame_began > 16666667ull && now - same_saved.began > 500000ull && same_pass_late(&same, now / 1000000) && ++same_rests <= 5)
        fprintf(stderr, "[latency] SSBU_SAME_PASS: frames take too long, pictures are drawn a pass later for %d s\n", SAME_REST_MS / 1000);
}
static void same_pass_post_first(Cpu *c, u64 user) {
    (void)user;
    c->x[0] = same_saved.sets; c->x[1] = same_saved.x1;
    rb_guest_writing(G2W(same_saved.sets + SETS_CHOSEN, 8), 8);
    st64(same_saved.sets + SETS_CHOSEN, (u64)same_saved.p.newest);
    same_saved.second = 1;
    c->pc = 0x710384fa10ull;   /* (re-enter wrapper at depth 0 for the second call) */
}
/* signature: 16 words, sha256 237d4d9426ba1130 */
HLE_WRAP(710384fa10) {
    if (same_saved.second) {
        same_saved.second = 0;
        dragoon_hook_after(c, same_pass_post_final, 0);
        WRAPPED_LAST(c, 710384fa10);
        return;
    }
    if (c->x[30] != 0x7103749b7cull || !same_on()) { WRAPPED_LAST(c, 710384fa10); return; }
    const u64 sets = c->x[0], x1 = c->x[1], began = rt_now_ns();
    const u64 lists[2] = {ld64(sets + SETS_LISTS), ld64(sets + SETS_SIZE + SETS_LISTS)};
    SamePick p = same_pass_pick(&same, game_fight_on(), ld8(sets + SETS_CHOSEN_ANY) != 0, (int)(ld64(sets + SETS_CHOSEN) & 1),
                                ld8(sets + SETS_RECORDED) != 0, (int)(ld64(sets + SETS_TO_RECORD) & 1), lists);
    if (same.now || !p.drawn) vi_picture_giving();
    same_saved.sets = sets; same_saved.x1 = x1; same_saved.began = began; same_saved.p = p;
    if (same.now && p.older_first) {
        dragoon_hook_after(c, same_pass_post_first, 0);
        WRAPPED_LAST(c, 710384fa10);
        return;
    }
    if (same.now) {
        rb_guest_writing(G2W(sets + SETS_CHOSEN, 8), 8);
        st64(sets + SETS_CHOSEN, (u64)p.newest);
    }
    dragoon_hook_after(c, same_pass_post_final, 0);
    WRAPPED_LAST(c, 710384fa10);
}
