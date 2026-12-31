/* Rollback netplay's wraps of game functions (SSBU_RB, hle_rb_core.c), apart so that they build
 * on every system: each is in the generated C of every build, wherever rollback runs. With
 * SSBU_RB unset each only calls the game's function (rb_lite_skip says no; the others call it
 * at once); on systems rollback is not written for (not Windows) hle_rb_core.c's stand-ins do the
 * same. The 13.0.5 addresses and what each function is are in hle_rb_core.c, by its function.
 *
 * The frame end and the player record builder are not here: they are the frame hooks' wraps
 * (hle_each_frame.c), which hle_rb_core.c registers on. */
#include "host.h"

int rb_lite_skip(Cpu *c, int group);                    /* a re-run frame leaves this presentation group out */
void rb_job_kick(Cpu *c, GuestFn *orig);                /* the task workers' kick: the safe point */
void rb_tree_node(Cpu *c, GuestFn *orig);               /* the task tree's walk (SSBU_RB_TREE) */
void rb_rand_draw(Cpu *c, GuestFn *orig, int which);    /* the script random generators (0 rand, 1 randf) */
int rb_skipf(Cpu *c, int which);                        /* a re-run frame leaves this function out (SSBU_RB_SKIPF) */
void rb_gc_step(Cpu *c, GuestFn *orig);                 /* the Lua collector's step (SSBU_RB_GC_RERUN) */
extern int rb_on;

int draw_late_kick(Cpu *c);                                      /* (hle_latency.c: SSBU_DRAW_LATE) */
int draw_late_effect(Cpu *c);
int draw_late_camera(Cpu *c);
int draw_late_effects(Cpu *c);
int draw_late_layer(Cpu *c);
int draw_late_safe_point(void);
void same_pass_safe_point(void);                                 /* (hle_latency.c: SSBU_SAME_PASS) */
void draw_late_run(Cpu *c, u64 lr, void (*kick)(Cpu *));
int vi_double_wait(Cpu *c);                                      /* (ipc_vi.c: SSBU_VI_DOUBLE) */
extern volatile LONG rb_fast;

static void same_pass_sp_post(Cpu *c, u64 user) { (void)c; (void)user; same_pass_safe_point(); }

/* FUN 0x7103549720: kicks the task workers. Right after the main loop's call to it returns is
 * the safe point where states are saved and loaded. */
/* signature: 16 words, sha256 d1a578dd945f0fbd */
HLE_WRAP(7103549720) {
    int safe_point = c->x[30] == 0x710374a0d4ull;
    GuestFn *orig = f_7103549720_orig;
    if (safe_point && rb_fast <= 0 && vi_double_wait(c)) return;
    if (safe_point && draw_late_safe_point()) orig = NULL;
    if (draw_late_kick(c)) return;
    if (!rb_on) {
        if (!orig) { c->x[0] = 0; if (safe_point) same_pass_safe_point(); return; }
        if (safe_point) dragoon_hook_after(c, same_pass_sp_post, 0);
        WRAPPED_LAST(c, 7103549720);
        return;
    }
    rb_job_kick(c, orig);
}
static void kick_now(Cpu *c) { rb_job_kick(c, f_7103549720_orig); }

/* The main loop's presentation callees, by group (SSBU_RB_LITE): each returns `ret` when a
 * re-run frame leaves it out. 1 camera, 2 UI, 4 lighting, 8 render layers, 16 recorder,
 * 32 dynamic resolution, 64 the effect emitters' tick. */
#define LITE(a, group, ret) do { if (rb_lite_skip(c, group)) { c->x[0] = (ret); return; } WRAPPED_LAST(c, a); } while (0)
/* signature: 16 words, sha256 f789212bc42da8c1 */
HLE_WRAP(710361d5f0) { if (draw_late_camera(c)) return; LITE(710361d5f0, 1, 0); }
/* signature: 16 words, sha256 e34905d68bcf5199 */
HLE_WRAP(7103618c80) { if (draw_late_camera(c)) return; LITE(7103618c80, 1, 0); }
/* signature: 16 words, sha256 37f50293dde03309 */
HLE_WRAP(7103864cb0) { if (draw_late_camera(c)) return; LITE(7103864cb0, 1, 0); }
/* signature: 16 words, sha256 6b0f9737340e8575 */
HLE_WRAP(7103619630) { if (draw_late_camera(c)) return; LITE(7103619630, 1, 0); }
/* signature: 16 words, sha256 5464bb21a5206c20 */
HLE_WRAP(7103619130) { if (draw_late_camera(c)) return; LITE(7103619130, 1, 0); }
/* signature: 16 words, sha256 9299926a178c8cb0 */
HLE_WRAP(7103632e00) { LITE(7103632e00, 2, 0); }
/* signature: 16 words, sha256 f920f7346c89bda2 */
HLE_WRAP(710361ed90) { LITE(710361ed90, 2, 0); }
/* signature: 16 words, sha256 41c1d5580f8021e4 */
HLE_WRAP(71035c1980) { LITE(71035c1980, 2, 0); }
/* signature: 16 words, sha256 4452cf3d65125bf1 */
HLE_WRAP(7103576550) { LITE(7103576550, 4, 0); }
/* signature: 16 words, sha256 988bdeb13724c499 */
HLE_WRAP(7103576210) { LITE(7103576210, 4, 0); }
/* signature: 16 words, sha256 d53da968ca375a14 */
HLE_WRAP(7103576970) { LITE(7103576970, 4, 0); }
/* signature: 16 words, sha256 2438a775b8d86c9d */
HLE_WRAP(71035941f0) { LITE(71035941f0, 4, 0); }
/* signature: 16 words, sha256 04abe7790f27c281 */
HLE_WRAP(7103785da0) { if (draw_late_layer(c)) return; LITE(7103785da0, 8, 0); }
/* signature: 16 words, sha256 8e36aaa2c026b144 */
HLE_WRAP(71036f31b0) { LITE(71036f31b0, 16, 0); }
/* signature: 16 words, sha256 71bbcba75fe77864 */
HLE_WRAP(71036f32f0) { LITE(71036f32f0, 16, 0); }
/* signature: 16 words, sha256 4828d5e9f7258960 */
HLE_WRAP(71036e73b0) { LITE(71036e73b0, 16, 0); }
/* signature: 16 words, sha256 42f46d5f264cd9c6 */
HLE_WRAP(71036f79c0) { LITE(71036f79c0, 16, 1); }
/* signature: 16 words, sha256 1c1d0f746c9a475b */
HLE_WRAP(71036194a0) { LITE(71036194a0, 32, 0); }
/* signature: 16 words, sha256 3f29e611e32ef3b3 */
HLE_WRAP(710356dd50) { if (draw_late_effect(c)) return; LITE(710356dd50, 64, 0); }
/* signature: 16 words, sha256 cc2369c077f7deb5 */
HLE_WRAP(710355baf0) { if (draw_late_effects(c)) return; WRAPPED_LAST(c, 710355baf0); }

/* (SSBU Arena's SKIPF, 4774203 + f9b673b; the 13.0.5 addresses from its table) Functions that do nothing a re-run frame
 * needs: with SSBU_RB_SKIPF=<bits> a frame run again returns from them at once (bit 0 the first here, ... bit 5 the last).
 * Default 37: bits 0, 2, 5 are skipped. Bits 1, 3 and 4 are NOT: a re-run frame does need them (skipping bit 1 was the
 * v0.5.0 stutter, #508; skipping bit 3 made the name tag above the fighter bounce; skipping bit 4, the computer
 * players' step, took the two games of a fight with Ice Climbers apart: the partner is one). See hle_rb_core.c rb_skipf. */
/* signature: 16 words, sha256 c5f6532aa6c3a56a */
HLE_WRAP(71022df110) { if (rb_skipf(c, 0)) return; WRAPPED_LAST(c, 71022df110); }
/* signature: 1 word, sha256 6b592f583029f628 */
HLE_WRAP(71022dec30) { if (rb_skipf(c, 1)) return; WRAPPED_LAST(c, 71022dec30); }
/* signature: 16 words, sha256 7286db578fc2228c */
HLE_WRAP(71022dc3d0) { if (rb_skipf(c, 2)) return; WRAPPED_LAST(c, 71022dc3d0); }
/* signature: 7 words, sha256 532479222ac7108a */
HLE_WRAP(7101357e20) { if (rb_skipf(c, 3)) return; WRAPPED_LAST(c, 7101357e20); }
/* signature: 7 words, sha256 532479222ac7108a */
HLE_WRAP(7101358ef0) { if (rb_skipf(c, 4)) return; WRAPPED_LAST(c, 7101358ef0); }
/* signature: 16 words, sha256 f39684531b855964 */
HLE_WRAP(710375f020) { if (rb_skipf(c, 5)) return; WRAPPED_LAST(c, 710375f020); }

/* FUN 0x71038fec40: one step of the Lua garbage collector. The main loop calls it again and again (return address
 * 0x71037480c0) while its frame has time left: hle_rb_core.c rb_gc_step times it, and can leave it out of re-run frames. */
/* signature: 16 words, sha256 cf7b0b812eb864d3 */
HLE_WRAP(71038fec40) {
    if (rb_on) { rb_gc_step(c, f_71038fec40_orig); return; }
    /* The loop gives the collector up to 1 ms (x20, in nanoseconds) if the frame has 5 of its 16.7 left: a sixteenth. But a
     * frame without a limit (SSBU_SPEED=0) takes 2 or 3 ms in all, and the collector had a third of that. So it gets a
     * sixteenth of the time since the last frame: as ever at 60 a second. x23 is when the loop began, negated. */
    static u64 began, most;
    if (c->x[30] == 0x71037480c0ull) {
        if (c->x[23] != began) { most = (began - c->x[23]) / 16; began = c->x[23]; }
        if (c->x[20] > most) c->x[20] = most;
    }
    WRAPPED_LAST(c, 71038fec40);
}

static void draw_late_post(Cpu *c, u64 lr) { draw_late_run(c, lr, kick_now); }

/* FUN 0x7103725030: walks the game's task tree once per logic step (SSBU_RB_TREE=1 times it). */
/* signature: 16 words, sha256 de9e1982b7c954d4 */
HLE_WRAP(7103725030) {
    u64 lr = c->x[30];
    if (lr == 0x710374cbd8ull) dragoon_hook_after(c, draw_late_post, lr);
    rb_tree_node(c, f_7103725030_orig);
}

/* app::sv_math::rand(Hash40, int) and randf(Hash40, float): who draws at a fight's start (the log). */
/* signature: 16 words, sha256 c552e251ac052f88 */
HLE_WRAP(7102275320) { rb_rand_draw(c, f_7102275320_orig, 0); }
/* signature: 16 words, sha256 c552e251ac052f88 */
HLE_WRAP(71022756c0) { rb_rand_draw(c, f_71022756c0_orig, 1); }

/* The game's own netcode under rollback on this game alone (hle_rb_solo.h). FUN 0x71016d5e50 releases the frames whose
 * pads every station sent, 0x71017547f0 hands the next one's pads to the main loop, 0x7101755160 reads an own player's
 * pad for the frame a delay ahead, 0x710015e200 numbers a connection's next packet, 0x71016cb360 receives Pia lockstep
 * messages (0x81 pads, 0x82 ping echo, 0x83 control, 0x84 delay). */
int rb_solo_release(Cpu *c, GuestFn *orig);             /* 0: not such a fight */
int rb_solo_handler(Cpu *c);
int rb_solo_pad(Cpu *c);
void rb_solo_packet(Cpu *c, GuestFn *orig);
void rb_solo_recv(Cpu *c, GuestFn *orig);
/* signature: 16 words, sha256 1fb9c6258e6b7bef */
HLE_WRAP(71016d5e50) { if (!rb_solo_release(c, f_71016d5e50_orig)) WRAPPED_LAST(c, 71016d5e50); }
/* signature: 16 words, sha256 5334cfc02c5ca132 */
HLE_WRAP(71017547f0) { if (!rb_solo_handler(c)) WRAPPED_LAST(c, 71017547f0); }
/* signature: 16 words, sha256 0b4adf8c44f20001 */
HLE_WRAP(7101755160) { if (!rb_solo_pad(c)) WRAPPED_LAST(c, 7101755160); }
/* signature: 8 words, sha256 8bad33389ac7209d */
HLE_WRAP(710015e200) { rb_solo_packet(c, f_710015e200_orig); }
/* signature: 16 words, sha256 1b51d22c9c651443 */
HLE_WRAP(71016cb360) { rb_solo_recv(c, f_71016cb360_orig); }
