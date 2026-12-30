/* Rollback on one game alone (runtime/hle_rb_solo.h) against a made-up lockstep, with no game. Two or three made-up games
 * play a toy fight (a state hashed from every pad each frame) on a lockstep written here with the game's memory layout: a
 * pad is numbered `delay` frames ahead and sent, a frame runs once every station's pads for it came, packets carry a rising
 * number and an older one is dropped, a frame's check is the script random generators before it. The first game plays the
 * fight with hle_rb_solo.h, the others wait for every pad. The link holds, loses and shifts packets, and the games' clocks
 * differ a little. It passes when every frame's state is the same on all of them, before the fight, in it and after it, the
 * checks agree, and the first game stood still no longer than allowed and did not make the others wait more than the
 * lockstep alone makes them. Usage: rbsolotest <one-way ms> <jitter ms> <loss %> <delay> <own delay, -1 auto> <players> <mode> [<clock>]
 * clock: how much faster the first game's clock runs, in %.
 * mode: solo, or lockstep (the first game waits too: what the others' waits are compared with), or a deliberate bug, which
 * must fail: packets (their numbers go back with a load), pads (a pad read again after it was sent), checks (sent for a
 * guessed frame), end (a guessed end of the fight is believed). Built and run by tests/test_rb_solo.py. */
#include <math.h>
#include <setjmp.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../runtime/hle_rb_net.h"
#include "../../runtime/net_ping.h"
typedef uint8_t u8; typedef uint16_t u16; typedef uint32_t u32; typedef uint64_t u64;
typedef int16_t i16; typedef int32_t i32; typedef int64_t i64;

/* ---- the guest's memory: one game's at a time ---- */
#define GAMES 4
#define HEAP 0x20000000ull
#define HEAP_N 0x80000u
#define DATA 0x71052C0000ull
#define DATA_N 0x10000u
typedef struct Mem { u8 heap[HEAP_N], data[DATA_N]; } Mem;
static Mem mem[GAMES], *M;
static u8 *at_(u64 a, size_t n) {
    if (a >= HEAP && a + n <= HEAP + HEAP_N) return M->heap + (a - HEAP);
    if (a >= DATA && a + n <= DATA + DATA_N) return M->data + (a - DATA);
    fprintf(stderr, "address %llx\n", (unsigned long long)a); abort();
}
#define LDST(b) static u##b ld##b(u64 a) { u##b v; memcpy(&v, at_(a, sizeof v), sizeof v); return v; } static void st##b(u64 a, u##b v) { memcpy(at_(a, sizeof v), &v, sizeof v); }
LDST(8) LDST(16) LDST(32) LDST(64)
#define P(T, a) ((const T *)at_(a, 1))
#define G2W(a, n) at_(a, n)

/* ---- what hle_rb_solo.h uses of hle_rb_core.c and the host ---- */
typedef struct Cpu { u64 x[31]; void *thread; } Cpu;
typedef void GuestFn(Cpu *);
typedef volatile long LONG; typedef volatile long long LONG64;
typedef int SRWLOCK;
#define SRWLOCK_INIT 0
#define AcquireSRWLockExclusive(l) ((void)(l))
#define ReleaseSRWLockExclusive(l) ((void)(l))
#define InterlockedIncrement(p) (++*(p))
#define InterlockedIncrement64(p) (++*(p))
#define PAD_FRAME_CTRL 0x71052C50F0ull
static struct { unsigned thread; long long frames, points; } S = {1};
static unsigned GetCurrentThreadId(void) { return 1; }
static void *rb_main_kthread;
static int rb_on = 1, net_mode = 2, net_online = 1, net_done, net_own_delay, net_own_fixed, rb_fast, rb_load_anyframe, we_sp_ok, pace_excused, io_on, io_want;
static int solo_armed, solo_live, solo_loaded, solo_own = -1; static u32 solo_done, solo_loading;
static long long net_rollbacks, net_depth[16], net_again, net_again_bad, rb_save_count, rb_load_count, rb_save_gpu_pages, rb_save_gpu_overrun, rb_gdef_saves, rb_gdef_inline, rb_gdef_pages, catch_over, catch_d_n[16];
static double rb_save_parts[8], rb_load_parts[8], rb_gdef_wait_ms; static u32 pre_frames; static LONG rb_vsync_skip, rb_ping_gen;
static double clock_now; static double now_ms(void) { return clock_now; }
static void sm_pre_reset(void) {}
static void dcd_pre_drop(const char *w) { (void)w; }
static void net_pre_reset(void) {}
void net_rb_counts_report(void) {}
static int io_confirmed(u32 k) { (void)k; return 1; }
static void rb_io_gate(u32 k) { (void)k; }
static double stretch; static int display_tick_stretch(double ms) { stretch += ms; return 1; }
static int own_set = -1; int online_delay_setting(void) { return own_set; }
static int own_gen; int online_delay_gen(void) { return own_gen; }
static int in_match = 1; int online_gn_match_now(void) { return in_match; }
static int solo_players(void);
static u32 net_remote_low(void) {
    u32 low = ~0u;
    for (int p = 0; p < solo_players(); p++) if (p != solo_own && !rbn_gone_known(p) && rbn_remote_newest(p) < low) low = rbn_remote_newest(p);
    return low;
}
static void net_rollback(Cpu *c, u64 frame, u32 key, u32 m);
static void rt_call(Cpu *c, u64 addr);
static int bug_packets, bug_pads, bug_checks, bug_end, bug_sent_clock;
#define fprintf(f, ...) (verbose ? fprintf(f, __VA_ARGS__) : 0)
static int verbose;
#include "../../runtime/hle_rb_solo.h"
#undef fprintf

/* ---- the made-up games ---- */
#define SELF HEAP
#define PC (HEAP + 0x60000)
#define QDATA (PC + 0x1000)
#define RINGS (HEAP + 0x64000)      /* the stations' two rings' frames */
#define RNGP (HEAP + 0x70000)
#define PKT (HEAP + 0x70100)        /* (a connection's packet number: + 8) */
#define TOY (HEAP + 0x70200)        /* +0 the state, +8 the frames run, +12 the fight is over, +16 guest vtick (ns, rewound on load!) */
#define SEND_BUF (HEAP + 0x73000)   /* 2 KiB wire send buffer ([SELF + 40]) */
#define RECV_BUF (HEAP + 0x74000)   /* 2 KiB wire recv buffer + 16-byte desc at +0x800 */
#define RECV_DESC (RECV_BUF + 0x800)
#define CAP 40
#define FIRST 65000                 /* the lockstep's first number: it goes over 65535 in the fight */
#define GO 100
#define TOTAL_MAX 40000
static int TOTAL = 4000;
static int games, delay, fight_len = 3000, lockstep_only;   /* (FIGHT=<frames>: a longer fight, and TOTAL after it) */
static double way, jitter, loss, catch_frame_ms, late_all, delay_all; static long late_all_n, delay_changes;
static u32 rs = 4711; static u32 rnd(void) { rs = rs * 1664525u + 1013904223u; return rs >> 8; }
static u64 mix(u64 h, u64 v) { h ^= v + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2); return h * 0xff51afd7ed558ccdull; }
static u64 after[GAMES][TOTAL_MAX + 200]; static u32 ran[GAMES];
static long waits[GAMES], fight_waits[GAMES], late_waits; static int me;

static u64 ring(int st, int history) { return SELF + 16344ull * (u64)st + (history ? 38768 : 45296); }
static u64 slot_of(u64 r, u64 k) { return ld64(r + 32) + 54 * ((ld64(r + 16) + k) % ld64(r)); }
static void push(u64 r, const u8 *e) {
    u64 n = ld64(r + 8), cap = ld64(r), last;
    if (n == cap) { st64(r + 16, (ld64(r + 16) + 1) % cap); n--; }   /* (the history drops its oldest) */
    last = n ? (ld64(r + 16) + n) % cap : ld64(r + 16);
    memcpy(at_(ld64(r + 32) + 54 * last, 54), e, 54); st64(r + 24, last); st64(r + 8, n + 1);
}
static void pop(u64 r) { u64 n = ld64(r + 8); if (n >= 2) st64(r + 16, (ld64(r + 16) + 1) % ld64(r)); if (n) st64(r + 8, n - 1); }
static u32 rng_check(void) { return ld32(RNGP + 32 + 12) ^ ld32(RNGP + 32 + 32); }
static void setup(int g) {
    M = &mem[g]; memset(M, 0, sizeof *M);
    st64(0x71052C4D08ull, HEAP + 0x71000); st64(HEAP + 0x71008, SELF); st64(PAD_FRAME_CTRL, PC);
    st64(SO_RNG, RNGP); st64(RNGP, RNGP + 16); st64(RNGP + 16, RNGP + 32); st64(RNGP + 24, RNGP + 72);
    st64(SELF + 40, SEND_BUF); st8(SELF + 68, 7); st8(SELF + 29, 0);
    st8(SELF + 1, (u8)g); st8(SELF + 65, (u8)(g && getenv("PEER_DELAY") ? atoi(getenv("PEER_DELAY")) : delay)); st8(SELF + 66, 1); st8(SELF + 98, 4); st8(SELF + 56, 1);
    st16(SELF + 2, FIRST); st16(SELF + 4, FIRST); st16(SELF + 6, FIRST);
    float trip = (float)(2 * way); memcpy(at_(SELF + 20, 4), &trip, 4);
    st32(PC + 8, 1); st8(PC + 13, (u8)((1 << games) - 1));
    st64(TOY + 16, 1000000000ull);
    for (int p = 0; p < 8; p++) {
        st8(SELF + 0x40000 + 38088 + 8ull * (u64)p, p < games ? (u8)p : 255); st8(SELF + 0x40000 + 38089 + 8ull * (u64)p, p < games);
        st64(PC + 768 + 72ull * (u64)p, 4); st64(PC + 800 + 72ull * (u64)p, QDATA + 64ull * (u64)p);
    }
    for (int s = 0; s < games; s++) { float ms = (float)(2 * way + jitter + 15); st16(SELF + 16344ull * (u64)s + 38728, FIRST); memcpy(at_(SELF + 16344ull * (u64)s + 38748, 4), &ms, 4); }
    for (int s = 0; s < games; s++) for (int h = 0; h < 2; h++) { st64(ring(s, h), CAP); st64(ring(s, h) + 32, RINGS + 54ull * CAP * (u64)(2 * s + h)); }
}
/* the packets: a number, how far its game is, its last frames, or a raw 0x81/0x82 wire packet */
typedef struct Pkt { double at; int from, to; u16 id, next; u32 msg_id; int n; u8 e[2 * CAP][54]; u8 wire[1280]; u32 wire_len; } Pkt;
static Pkt *pk; static int npk, pk_cap; static double last_due[GAMES][GAMES]; static u16 seen[GAMES][GAMES]; static long dropped;
static void number_orig(Cpu *c) { u64 a = c->x[0]; st16(a + 8, (u16)(ld16(a + 8) + 1)); c->x[0] = ld16(a + 8); }
static void queue_wire_pkt(int from, int to, u32 msg_id, const u8 *wire, u32 wire_len, u16 id) {
    if (rnd() % 1000 < loss * 10) return;
    if (npk == pk_cap) pk = realloc(pk, sizeof *pk * (size_t)(pk_cap = pk_cap ? 2 * pk_cap : 256));
    Pkt *k = &pk[npk++]; memset(k, 0, sizeof *k);
    k->from = from; k->to = to; k->id = id; k->msg_id = msg_id;
    k->wire_len = wire_len > sizeof k->wire ? (u32)sizeof k->wire : wire_len;
    memcpy(k->wire, wire, k->wire_len);
    double due = clock_now + way + jitter * (rnd() % 1000) / 1000.0;
    if (due < last_due[from][to]) due = last_due[from][to];
    k->at = last_due[from][to] = due;
}
static void send_all(void) {
    Cpu c = {{PKT}};
    if (me == 0 && !bug_packets) rb_solo_packet(&c, number_orig); else number_orig(&c);
    for (int to = 0; to < games; to++) {
        if (to == me) continue;
        if (rnd() % 1000 < loss * 10) continue;
        if (npk == pk_cap) pk = realloc(pk, sizeof *pk * (size_t)(pk_cap = pk_cap ? 2 * pk_cap : 256));
        Pkt *k = &pk[npk++]; memset(k, 0, sizeof *k);
        k->from = me; k->to = to; k->id = (u16)c.x[0]; k->next = ld16(SELF + 2); k->n = 0; k->msg_id = 129;
        u16 got = ld16(SELF + 16344ull * (u64)to + 38728);   /* (what it says it ran: only newer frames) */
        for (int h = 1; h >= 0; h--) for (u64 j = 0; j < ld64(ring(me, h) + 8); j++) {
            u64 a = slot_of(ring(me, h), j);
            if ((i16)(ld16(a) - got) >= -12 && k->n < 2 * CAP) memcpy(k->e[k->n++], at_(a, 54), 54);
        }
        double due = clock_now + way + jitter * (rnd() % 1000) / 1000.0;
        if (due < last_due[me][to]) due = last_due[me][to];
        k->at = last_due[me][to] = due;
    }
}
static void recv_nop(Cpu *c) { (void)c; }
static void receive(void) {
    int w = 0;
    for (int i = 0; i < npk; i++) {
        Pkt *k = &pk[i];
        if (k->to != me || k->at > clock_now) { if (w != i) pk[w] = pk[i]; w++; continue; }
        u64 st = SELF + 16344ull * (u64)k->from, r = ring(k->from, 0), h = ring(k->from, 1), had = PKT + 0x20 + 2ull * (u64)k->from;
        if (k->id && (i16)(k->id - ld16(had)) < 1) { dropped++; continue; }   /* (in the game's memory, as the receiver's is) */
        if (k->id) st16(had, k->id);
        /* if game 0 is in host lockstep HLE, deliver via rb_solo_recv with real wire bytes */
        if (me == 0 && SO.hle_active && (k->msg_id == 129 || k->msg_id == 130)) {
            u8 wire[1280]; u32 wlen = 0;
            if (k->wire_len > 0) {
                wlen = k->wire_len; memcpy(wire, k->wire, wlen);
            } else {
                memset(wire, 0, 16);
                memcpy(wire + 8, &k->next, 2);
                wire[13] = ld8(SELF + 68);
                u32 pos = 16, cnt = 0;
                int j0 = k->n > 40 ? k->n - 40 : 0;
                for (int j = j0; j < k->n && cnt < 40; j++) {
                    u8 np = k->e[j][5]; if (np > 8) continue;
                    u32 stride = solo_entry_stride(np);
                    if (pos + stride > sizeof wire) break;
                    memcpy(wire + pos, k->e[j], stride);
                    pos += stride; cnt++;
                }
                wire[11] = (u8)cnt; wlen = pos;
            }
            memcpy(at_(RECV_BUF, wlen), wire, wlen);
            st32(RECV_DESC, wlen); st64(RECV_DESC + 8, RECV_BUF);
            Cpu rc = {{SELF, (u64)k->from, k->msg_id, RECV_DESC}};
            rb_solo_recv(&rc, recv_nop);
            continue;
        }
        /* remote game receiving a wire 0x81 packet from game 0's host HLE: unpack entries and echo 0x82 if requested */
        if (k->wire_len >= 16 && k->msg_id == 129) {
            u16 ack_next; memcpy(&ack_next, k->wire + 8, 2);
            if ((i16)(ack_next - ld16(st + 38728)) > 0) st16(st + 38728, ack_next);
            if (k->wire[12] & 1) {   /* echo 0x82 ping back verbatim (as real Smash does: hdr+8 is sender's own ack_next) */
                u8 pong[16]; memcpy(pong, k->wire, 16);
                queue_wire_pkt(me, k->from, 130, pong, 16, 0);
                /* DUP_PONGS=<n>: also send n delayed duplicate 0x82 echoes (+60, +160, +300 ms) without perturbing rnd()/last_due */
                static int dup_pongs = -1;
                if (dup_pongs < 0) { const char *e = getenv("DUP_PONGS"); dup_pongs = e && *e ? atoi(e) : 0; }
                if (dup_pongs > 0 && npk > 0) {
                    Pkt base = pk[npk - 1];
                    for (int d = 1; d <= dup_pongs; d++) {
                        if (npk == pk_cap) pk = realloc(pk, sizeof *pk * (size_t)(pk_cap = pk_cap ? 2 * pk_cap : 256));
                        pk[npk] = base;
                        pk[npk].at = base.at + 40.0 * d + 20.0 * d * d;
                        npk++;
                    }
                }
            }
            u32 cnt = k->wire[11], off = 16;
            for (u32 j = 0; j < cnt && off + 18 <= k->wire_len; j++) {
                u8 np = k->wire[off + 5]; if (np > 8) break;
                u32 stride = solo_entry_stride(np);
                if (off + stride > k->wire_len) break;
                u8 ent[54] = {0}; memcpy(ent, k->wire + off, stride); off += stride;
                u16 num; memcpy(&num, ent, 2);
                int found = 0;
                for (int q = 0; q < 2; q++) { u64 rr = q ? h : r; for (u64 z = 0; z < ld64(rr + 8); z++) if (ld16(slot_of(rr, z)) == num) { memcpy(at_(slot_of(rr, z), 54), ent, 54); found = 1; } }
                if (found || (i16)(num - ld16(SELF + 2)) < 0 || ld64(r + 8) == CAP) continue;
                u64 n = ld64(r + 8); push(r, ent);
                for (u64 z = n; z > 0 && (i16)(ld16(slot_of(r, z - 1)) - num) > 0; z--) { u8 t[54]; memcpy(t, at_(slot_of(r, z - 1), 54), 54); memcpy(at_(slot_of(r, z), 54), t, 54); memcpy(at_(slot_of(r, z - 1), 54), ent, 54); }
            }
            continue;
        }
        if ((i16)(k->next - ld16(st + 38728)) > 0) st16(st + 38728, k->next);
        for (int j = 0; j < k->n; j++) {
            u16 num; memcpy(&num, k->e[j], 2);
            int found = 0;
            for (int q = 0; q < 2; q++) { u64 rr = q ? h : r; for (u64 z = 0; z < ld64(rr + 8); z++) if (ld16(slot_of(rr, z)) == num) { memcpy(at_(slot_of(rr, z), 54), k->e[j], 54); found = 1; } }
            if (found || (i16)(num - ld16(SELF + 2)) < 0 || ld64(r + 8) == CAP) continue;
            u64 n = ld64(r + 8); push(r, k->e[j]);
            for (u64 z = n; z > 0 && (i16)(ld16(slot_of(r, z - 1)) - num) > 0; z--) { u8 t[54]; memcpy(t, at_(slot_of(r, z - 1), 54), 54); memcpy(at_(slot_of(r, z), 54), t, 54); memcpy(at_(slot_of(r, z - 1), 54), k->e[j], 54); }
        }
    }
    npk = w;
}
static void release_orig(Cpu *c) {
    u64 self = c->x[0]; u16 next = ld16(self + 2); u64 most = 0;
    {   /* (main+0x16d65d0: self+6 tracks the oldest station's next frame across all active stations) */
        u16 oldest = next;
        for (int s = 0; s < games; s++) {
            u16 u = s == me ? next : ld16(self + 16344ull * (u64)s + 38728);
            if ((i16)(u - oldest) < 0) oldest = u;
        }
        if ((i16)(oldest - ld16(self + 6)) > 0) st16(self + 6, oldest);
    }
    for (int p = 0; p < games; p++) { u64 n = ld64(PC + 776 + 72ull * (u64)p); if (p == 0 || n < most) most = n; }
    if (most == 3) return;
    u8 need = ld8(self + 60) ? ld8(self + 66) : ld8(self + 65);
    for (int s = 0; s < games; s++) {
        if (ld64(ring(s, 0) + 8) < need) return;
        for (u64 j = 0; j < need; j++) if (ld16(slot_of(ring(s, 0), j)) != (u16)(next + j)) return;
    }
    st8(self + 60, 1);
    for (int s = 0; s < games; s++) {
        u8 e[54]; memcpy(e, at_(slot_of(ring(s, 0), 0), 54), 54);
        if (s == ld8(self + 1) && ld8(self + 56)) { u32 w[2] = {rng_check(), 1u << s}; memcpy(e + solo_entry_check(e), w, 8); }
        pop(ring(s, 0)); push(ring(s, 1), e);
        u64 q = PC + 768 + 72ull * (u64)s, n = ld64(q + 8), last = n ? (ld64(q + 16) + n) % 4 : ld64(q + 16);
        st64(ld64(q + 32) + 8 * last, solo_entry_pad(e, 0)); st64(q + 24, last); st64(q + 8, n + 1);
    }
    st16(self + 2, (u16)(next + 1)); st8(PC + 14, ld8(PC + 13));
}
static int handler_orig(void) {
    for (int p = 0; p < games; p++) if (!ld64(PC + 776 + 72ull * (u64)p)) return 0;
    for (int p = 0; p < games; p++) { u64 q = PC + 768 + 72ull * (u64)p; st64(PC + 696 + 8ull * (u64)p, ld64(ld64(q + 32) + 8 * ld64(q + 16))); pop(q); }
    return 1;
}
/* what a player holds when it is asked: a new pad every 9 reads, near the fight's end every one (guesses all wrong) */
static u32 reads[GAMES]; static u64 held[GAMES];
static u64 read_pad(void) { u32 f = ld32(TOY + 8); if (reads[me]++ % 9 == 0 || (f > (u32)(GO + fight_len - 20) && f < (u32)(GO + fight_len + 60))) held[me] = (mix((u64)me + 1, reads[me]) & 0x1ffff) | (mix(reads[me], 7) & 0xffff) << 32; return held[me]; }
static void rt_call(Cpu *c, u64 addr) {
    if (addr == SO_FN_READ_PAD) {
        st64(c->x[1], read_pad());
        c->x[0] = 1;
    } else if (addr == SO_FN_SEND_PKT) {
        Cpu pc = {{PKT}};
        if (me == 0 && !bug_packets) rb_solo_packet(&pc, number_orig); else number_orig(&pc);
        u32 plen = (u32)c->x[3];
        const u8 *buf = P(u8, c->x[2]);
        for (int to = 0; to < games; to++) {
            if (to == me) continue;
            queue_wire_pkt(me, to, (u32)c->x[1], buf, plen, (u16)pc.x[0]);
        }
    } else if (addr == SO_FN_PIA_SEND) {
        queue_wire_pkt(me, (int)c->x[1], (u32)c->x[2], P(u8, c->x[3]), (u32)c->x[4], 0);
    } else if (addr == SO_FN_IS_OVER) {
        c->x[0] = 0;   /* (toy test keeps running post-fight frames to TOTAL) */
    } else if (addr == SO_FN_PIA_OVER || addr == SO_FN_STEP_END) {
        if (addr == SO_FN_STEP_END) st8(c->x[0] + 0x62, 6);
    }
}
static void step_once(void) {
    u64 pad; Cpu c = {{PC, HEAP + 0x72000, (u64)me}};
    if (me == 0 && !lockstep_only && !bug_pads && rb_solo_pad(&c)) pad = ld64(HEAP + 0x72000); else pad = read_pad();
    if ((u16)(ld16(SELF + 4) - ld16(SELF + 2)) <= ld8(SELF + 65)) {
        u8 e[54] = {0}; u16 num = ld16(SELF + 4); u64 v = (pad & 0x3ffff) << 16 | (pad >> 32 & 0xffff);
        memcpy(e, &num, 2); e[5] = 1; memcpy(e + 10, &v, 8);
        push(ring(me, 0), e); st16(SELF + 4, (u16)(num + 1));
    }
    i64 ns = (i64)ld64(TOY + 16);
    if (ns - (i64)ld64(SELF + 136) >= 16000000) { st64(SELF + 136, (u64)ns); send_all(); }
}
static i64 bug_sent136, bug_sent144;
static void step(void) {   /* (as hle_online_delay.c wraps it) */
    if (me == 0 && !lockstep_only) {
        Cpu hc = {{SELF}};
        if (rb_solo_hle_step(&hc, SELF)) return;
    }
    for (int k = 0; k < 4; k++) {
        int solo = me == 0 && !lockstep_only ? rb_solo_step_before(SELF) : 0;
        if (solo && bug_sent_clock && rb_fast <= 1) {
            if (bug_sent136 > (i64)ld64(SELF + 136)) st64(SELF + 136, (u64)(bug_sent136 - 2000000));
            if (bug_sent144 > (i64)ld64(SELF + 144)) st64(SELF + 144, (u64)bug_sent144);
        }
        step_once();
        if (solo && bug_sent_clock && rb_fast <= 1) {
            i64 a = (i64)ld64(SELF + 136), b = (i64)ld64(SELF + 144);
            if (a != bug_sent136 - 2000000 && a > bug_sent136) bug_sent136 = a;
            if (b > bug_sent144) bug_sent144 = b;
        }
        if (solo) rb_solo_step_after(SELF);
        if (!solo || !rb_solo_step_again(SELF)) break;
    }
}
static void toy_frame(void) {   /* the frame's logic: the pads in, the state on; late in the fight one state in 5 ends it, so also a guessed one */
    u64 h = ld64(TOY); u32 f = ld32(TOY + 8) + 1;
    for (int p = 0; p < games; p++) h = mix(h, ld64(PC + 696 + 8ull * (u64)p));
    st64(TOY, h); st32(TOY + 8, f);
    st32(RNGP + 32 + 12, (u32)h); st32(RNGP + 32 + 32, (u32)(h >> 40) * 7);
    if (f >= (u32)(GO + fight_len) && h % 5 == 0) st32(TOY + 12, 1);
    if (f < TOTAL + 200) after[me][f] = h;
    if (f > ran[me]) ran[me] = f;
}

/* ---- the first game's states, as hle_rb_core.c keeps them ---- */
#define KEPT 16
static struct { u32 key; int live; Mem m; } kept[KEPT];
static jmp_buf back; static long loads; static double shown_at, stood; static int first_shown;
static void net_rollback(Cpu *c, u64 frame, u32 key, u32 m) {
    (void)c; (void)frame;
    int best = -1;
    for (int i = 0; i < KEPT; i++) if (kept[i].live && kept[i].key < m && (best < 0 || kept[i].key > kept[best].key)) best = i;
    if (best < 0) { printf("FAILED: no state before frame %u (at %u)\n", m, key); exit(1); }
    memcpy(M, &kept[best].m, sizeof *M);
    for (int i = 0; i < KEPT; i++) if (kept[i].key > kept[best].key) kept[i].live = 0;
    solo_done = kept[best].key; solo_loaded = 1; rb_fast = (int)(key - solo_done); net_rollbacks++; net_depth[rb_fast & 15]++; loads++;
    {   /* (CORRUPT_TRIP=<ms>: simulate Smash's lockstep RTT at +38748 collapsing on a rollback load) */
        const char *ct = getenv("CORRUPT_TRIP");
        if (ct && *ct) {
            float ms = (float)atof(ct);
            for (int s = 1; s < games; s++) memcpy(at_(SELF + 16344ull * (u64)s + 38748, 4), &ms, 4);
        }
    }
    longjmp(back, 1);
}
static int fight_flag(void) { u32 f = ld32(TOY + 8); return f >= GO && !ld32(TOY + 12); }
static int safe_point(void) {   /* 1: a frame run again is over, the next one follows at once */
    int was = solo_live, on = 0;
    if (bug_end && was && !fight_flag() && rb_fast <= 0) solo_end("believed"); else on = solo_fight(fight_flag());
    if (!on) return 0;
    if (!was) { S.frames = 0; rbn_reset(solo_players(), solo_own, 0); solo_seed(); we_sp_ok = 1; memset(kept, 0, sizeof kept); net_rollbacks = 0; }
    S.frames++;
    kept[solo_done % KEPT].key = solo_done; kept[solo_done % KEPT].live = 1; memcpy(&kept[solo_done % KEPT].m, M, sizeof *M);
    int catch_last = 0;
    if (rb_fast > 0 && --rb_fast == 0) catch_last = 1;
    if (rb_fast > 0) return 1;
    if (catch_last && solo_take_rolled_same()) return 1;   /* (continue straight into frame K with rb_fast == 0, matching Smash's main loop) */
    solo_frame(solo_done);
    if (bug_checks) SO.rng[(solo_done) & (SO_KEEP - 1)] ^= net_remote_low() < solo_done;
    return 0;
}
static int wire_self_test(void) {
    /* Verify bit-exact pad packing/unpacking & 0x81 wire packet stride for n_pads = 1..8 */
    for (int np = 1; np <= 8; np++) {
        u64 pads[8];
        for (int j = 0; j < np; j++)
            pads[j] = ((u64)(0x12345u + j * 131u) & 0x3ffffull) | (((u64)((j * 37 + 19) & 0xff) | ((u64)((j * 71 + 5) & 0xff) << 8)) << 32);
        u8 e[SO_ENTRY];
        u32 chk = 0xdead0000u | (u32)np, mask = 1u << (np & 7);
        solo_pack_entry(e, (u16)(65530 + np), 0, 0, np, pads, chk, mask);
        for (int j = 0; j < np; j++) {
            u64 got = solo_entry_pad(e, j);
            if (got != pads[j]) { printf("WIRE FAILED: np=%d j=%d got=%#llx want=%#llx\n", np, j, (unsigned long long)got, (unsigned long long)pads[j]); return 1; }
        }
        u32 gchk = 0, gmask = 0;
        memcpy(&gchk, e + solo_entry_check(e), 4);
        memcpy(&gmask, e + solo_entry_check(e) + 4, 4);
        if (gchk != chk || gmask != mask) { printf("WIRE FAILED check: np=%d got=%#x/%#x want=%#x/%#x\n", np, gchk, gmask, chk, mask); return 1; }
        /* pack 5 entries into a 0x81 wire packet and parse them back */
        memset(SO.own_e_key, 0, sizeof SO.own_e_key);
        for (u32 k = 10; k < 15; k++) {
            solo_pack_entry(SO.own_e[k], (u16)(1000 + k), 0, 0, np, pads, chk + k, mask);
            SO.own_e_key[k] = k;
        }
        u8 pkt[1024];
        u32 plen = solo_build_pkt(pkt, sizeof pkt, 0x1122334455667788ull, 1005, 3, 1, 7, 10, 14);
        if (!plen || pkt[11] != 5 || pkt[12] != 1 || pkt[13] != 7) { printf("WIRE FAILED pkt header: np=%d plen=%u cnt=%u\n", np, plen, pkt[11]); return 1; }
        u32 off = 16;
        for (u32 idx = 0; idx < pkt[11]; idx++) {
            u32 stride = solo_entry_stride(pkt[off + 5]);
            if (off + stride > plen) { printf("WIRE FAILED bounds: np=%d idx=%u off=%u stride=%u plen=%u\n", np, idx, off, stride, plen); return 1; }
            u8 ue[SO_ENTRY] = {0}; memcpy(ue, pkt + off, stride); off += stride;
            u16 fn; memcpy(&fn, ue, 2);
            if (fn != (u16)(1010 + idx)) { printf("WIRE FAILED fnum: np=%d idx=%u fn=%u\n", np, idx, fn); return 1; }
            for (int j = 0; j < np; j++)
                if (solo_entry_pad(ue, j) != pads[j]) { printf("WIRE FAILED pkt pad: np=%d idx=%u j=%d\n", np, idx, j); return 1; }
        }
    }
    puts("wire: OK (1..8 pads round-trip exact)");
    return 0;
}
static void pass(void) {   /* one turn of the main loop */
    Cpu c = {{SELF}}; int solo = me == 0 && !lockstep_only, go;
    if (solo) setjmp(back);
    do {
        st64(TOY + 16, ld64(TOY + 16) + 16666667ull);   /* (kernel.c rb_clock_fixed: +16.67 ms per safe point, rewound by load!) */
        c.x[0] = SELF;
        if (!solo || !rb_solo_release(&c, release_orig)) { c.x[0] = SELF; release_orig(&c); }
        c.x[0] = PC;
        if (solo && rb_solo_handler(&c)) go = (int)c.x[0]; else go = handler_orig();
        if (go) toy_frame();
        else {
            u32 f = ld32(TOY + 8); waits[me]++;
            if (f > GO + 300 && f < (u32)(GO + fight_len)) fight_waits[me]++;
        }
        if (solo && rb_fast > 0 && catch_frame_ms > 0) clock_now += catch_frame_ms;
        step();
    } while (solo && safe_point());
}
int main(int argc, char **argv) {
    if (argc >= 2 && !strcmp(argv[1], "wire")) return wire_self_test();
    if (argc < 8) { puts("usage: rbsolotest <one-way ms> <jitter ms> <loss %> <delay> <own delay> <players> <mode> [<clock>]"); return 2; }
    way = atof(argv[1]); jitter = atof(argv[2]); loss = atof(argv[3]); delay = atoi(argv[4]); own_set = atoi(argv[5]); games = atoi(argv[6]);
    if (getenv("SEED")) rs = (u32)atoi(getenv("SEED")) * 7919u;   /* (another line, and the games started at other times) */
    const char *mode = argv[7]; verbose = getenv("VERBOSE") != NULL;
    lockstep_only = !strcmp(mode, "lockstep"); bug_packets = !strcmp(mode, "packets"); bug_pads = !strcmp(mode, "pads");
    bug_checks = !strcmp(mode, "checks"); bug_end = !strcmp(mode, "end"); bug_sent_clock = !strcmp(mode, "sent_clock");
    if (getenv("FIGHT")) { fight_len = atoi(getenv("FIGHT")); if (fight_len > TOTAL_MAX - 1000) fight_len = TOTAL_MAX - 1000; TOTAL = fight_len + 1000; }
    if (getenv("CATCH_FRAME_MS")) catch_frame_ms = atof(getenv("CATCH_FRAME_MS"));
    const double period[GAMES] = {1000.0 / 60 / (1 + (argc > 8 ? atof(argv[8]) : 0) / 100), 1000.0 / 60 * 1.0004, 1000.0 / 60 * 0.9998, 1000.0 / 60 * 1.0002};
    double next[GAMES] = {0, 7, 12, 4};
    if (getenv("SEED")) for (int i = 0; i < GAMES; i++) next[i] = rnd() % 200;
    for (int g = 0; g < games; g++) setup(g);
    solo_armed = !lockstep_only; SO.saw_match = 1;
    double t_go = 0, t_over = 0;
    for (;;) {
        int g = 0; for (int i = 1; i < games; i++) if (next[i] < next[g]) g = i;
        me = g; M = &mem[g]; clock_now = next[g];
        if (clock_now > 200000 + (TOTAL - 4000) * 20.0) break;
        receive(); stretch = 0; pass();
        next[g] += period[g] + (g ? 0 : stretch);
        while (catch_frame_ms > 0 && next[g] < clock_now) next[g] += period[g];
        {   static double next_stall = -1; static u32 sq = 12345;
            const char *st = getenv("STALLS"); double ev, ms;
            if (g == 1 && st && sscanf(st, "%lf:%lf", &ev, &ms) == 2 && ev > 0) {
                if (next_stall < 0) next_stall = 6000;
                if (clock_now > next_stall) {
                    sq = sq * 1664525u + 1013904223u; next[g] += ms * (0.4 + (sq >> 8) % 1000 / 1000.0);
                    sq = sq * 1664525u + 1013904223u; next_stall = clock_now + ev * 1000 * (0.5 + (sq >> 8) % 1000 / 1000.0);
                }
            }
        }
        {   static int stall_done; const char *st = getenv("STALL"); int at; double ms;
            if (g == 1 && st && !stall_done && sscanf(st, "%d:%lf", &at, &ms) == 2 && ld32(TOY + 8) >= (u32)at) {
                stall_done = 1; next[g] += ms;
            }
        }
        {   static int md_done; const char *md = getenv("MID_DELAY"); int at, val;
            if (!g && md && !md_done && sscanf(md, "%d:%d", &at, &val) == 2 && ld32(TOY + 8) >= (u32)at) {
                md_done = 1; own_set = val; own_gen++;
            }
        }
        {   /* (WAY_STEP=<frame>:<ms>: from that frame on one way takes this long) */
            static int done; const char *ws = getenv("WAY_STEP"); int at; double ms;
            if (!g && ws && !done && sscanf(ws, "%d:%lf", &at, &ms) == 2 && ld32(TOY + 8) >= (u32)at) { done = 1; way = ms; }
        }
        {   /* (what the first game played with: how late the others' pads came, by the frame; how often its delay changed) */
            static int e; static u32 at;
            if (!g && solo_live && solo_done > 600 && solo_done != at && rb_fast <= 0) {
                at = solo_done; late_all += (double)(i32)(solo_done - net_remote_low()); late_all_n++; delay_all += SO.e;
                if (e && SO.e != e) delay_changes++;
                e = SO.e;
            }
        }
        {   /* (REPLAY_TRIP=<trace file from SSBU_RB_SOLO_TRACE>: feed recorded RTT ms per frame into station 1) */
            static FILE *tf; static int tf_init; static u32 tf_k; static double tf_trip = -1;
            if (!tf_init) { const char *p = getenv("REPLAY_TRIP"); tf = p && *p ? fopen(p, "r") : NULL; tf_init = 1; }
            if (!g && tf && solo_live) {
                u32 f = solo_done;
                while (tf_k < f) {
                    u32 k, nw, us, rl; double tr;
                    if (fscanf(tf, "%u %u %u %lf %u %*d %*d %*d", &k, &nw, &us, &tr, &rl) != 5) { fclose(tf); tf = NULL; break; }
                    tf_k = k; tf_trip = tr;
                }
                if (tf_trip > 0 && tf_trip < 5000) {
                    float ms = (float)tf_trip;
                    memcpy(at_(SELF + 16344ull * 1 + 38748, 4), &ms, 4);
                }
            }
        }
        if (!g) { u32 f = ld32(TOY + 8); if (f == GO + 300 && !t_go) t_go = clock_now; if (f == (u32)(GO + fight_len) && !t_over) t_over = clock_now; }
        int all = 1; for (int i = 0; i < games; i++) all &= ran[i] >= TOTAL;
        if (all) break;
    }
    u32 bad = 0; for (u32 f = 1; f < TOTAL && !bad; f++) for (int i = 1; i < games; i++) if (after[i][f] != after[0][f]) bad = f;
    if (!lockstep_only && dropped) { printf("%s: FAILED: the others dropped %ld packets numbered as older ones\n", mode, dropped); return 1; }
    double speed = t_over > t_go ? (fight_len - 300) * 1000.0 / 60 / (t_over - t_go) * 100 : 0;
    long theirs = 0; for (int i = 1; i < games; i++) theirs += fight_waits[i];
    long long again = 0; for (int i = 0; i < 16; i++) again += i * net_depth[i];
    printf("%s: frames run %u %u, first different %u, checks alike %lld different %lld, rollbacks %ld, stood still %ld, the others %ld, speed %.2f %%, own delay %d, packets dropped %ld, deep6plus %lld, trip %d, hle %d pongs %lld, late %.2f, mean delay %.2f, changed %ld, run again %lld\n",
           mode, ran[0], ran[1], bad, SO.cmp_ok, SO.cmp_bad, loads, fight_waits[0], theirs, speed, SO.e, dropped, net_depth[6] + net_depth[7] + net_depth[8], SO.trip[1], SO.hle, SO.hle_pongs,
           late_all_n ? late_all / late_all_n : 0.0, late_all_n ? delay_all / late_all_n : 0.0, delay_changes, again);
    if (ran[0] < TOTAL || ran[1] < TOTAL) { puts("FAILED: the games did not get to the end"); return 1; }
    if (bad) { puts("FAILED: the games went apart"); return 1; }
    if (!lockstep_only && (SO.cmp_bad || SO.cmp_ok < 1000)) { puts("FAILED: the checks"); return 1; }
    return 0;
}
