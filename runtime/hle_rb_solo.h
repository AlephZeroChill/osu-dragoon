/* Rollback on this game alone (part of hle_rb_core.c, included there).
 *
 * An Online match whose other players' games play the game's own netcode - a console, rollback off, another build, or
 * three and more players - is a lockstep: every game sends its pads for the frame `delay` ahead, and a frame runs once
 * every player's pads for it came. That is a rule about which pads a frame runs with, not about when it runs. So this game
 * runs its frames before the other players' pads are here, on a guess, and runs them again when a guess was wrong, as in a
 * rollback match; nobody else can tell. It stands still only once the other player's pads are RBN_MAX_BACK frames late.
 *
 * WHO DOES WHAT. The game's netcode goes on as it is: its step (main+0x16d7730, `self` below) reads this player's pad,
 * numbers it, sends it, and answers for the match's end; its release (main+0x16d5e50) takes the frames that every station
 * sent and checks that the games agree. Only its pad handler (main+0x17547f0), which the main loop asks "is there a frame
 * to run, and with which pads", answers from hle_rb_net.c's queues here.
 *
 * NUMBERS. The lockstep numbers its frames in 16 bits (self+2: the next one to release, self+4: the next own pad). Here a
 * fight's frames count from 1, its first safe point; lockstep number = SO.base + that. Not the logic frame, which stands
 * still in a slow motion while the lockstep goes on.
 *
 * THE LEAD. With the game's delay D a pad read in frame X is for frame X + D + 1, and D was chosen so that it is there in
 * time. With an own delay of e frames (SO.e, the settings menu's number) it is for X + e; to be there in time all the same
 * this game has to run earlier. How much earlier is measured (solo_pace): the time from sending a pad to hearing that the
 * other game used it, less the round trip, is how early the pad was there. That is kept at a frame and a half and what the
 * line's jitter asks for: any less and the other game waits, any more and this one guesses more than it has to. The first
 * seconds of a fight run up to 5 % faster for it, the own delay going down frame by frame; later the pace is trimmed by a
 * percent or less, as two PCs' clocks differ a little and a trip changes.
 *
 * THE OWN DELAY on Auto. Every frame of it is a frame of input lag, and every frame it is short makes the others' pads
 * come a frame later than this game needs them. How late they come decides what the player sees (tools/dev/rbsolotest.c, a
 * new pad every 9 frames): on time, no rollbacks; half a frame late on average, half the new pads roll back, by one
 * frame; a frame late, all of them do; later still, all of them do and by more frames. And here every little waver of
 * the others' sticks is a new pad: only rollback's own link sends them smoothed (rbn_local), and to leave one out would put
 * the games apart. So Auto takes the least delay with which the pads come on time or less than about half a frame late.
 * The start is worked out from the round trip (solo_auto_start); from then on the lateness itself is measured, at each
 * frame run, once a second (solo_auto): it holds whatever the line does, how ever many players there are and whatever
 * delay the others play with. It goes up after a few seconds of late pads and down only after many calm ones, as a
 * change is felt in the hands. Above SO_AUTO_FELT frames the lag costs more than a rollback of a frame, so there a frame
 * more of lateness is let be.
 *
 * A LOAD puts the netcode's memory back as well. What went out before stays as it was: the pad of a frame is read once and
 * kept here (solo_pad), the frames run again send nothing (solo_step_before), the packets go on from the last number
 * given (rb_solo_packet; the other game drops a packet with an older one), and the check of a frame, the state of the script
 * random generators, is sent and compared only once every pad before it is real (solo_checks).
 *
 * SSBU_RB_SOLO=0: off, such a match waits for every pad as on a console. */
#define SO_STEP 0x71052C4D08ull      /* -> +8: the lockstep's object */
#define SO_RNG 0x71052C35B0ull       /* -> -> {begin, end}: the script random generators, 20 bytes each */
#define SO_PIA_ROOT 0x71052C4C58ull  /* -> +8 -> +136: Pia session manager (active station mask at +0xa000) */
#define SO_FN_SEND_PKT 0x71016cfcf0ull  /* (self, msg_id, buf_va, len, flag) */
#define SO_FN_PIA_SEND 0x71016b6520ull  /* (pia_mgr, station, msg_id, buf_va, len, 0) */
#define SO_FN_READ_PAD 0x7101755160ull  /* (pad_mgr, out_va, slot) */
#define SO_FN_IS_OVER  0x71016acd30ull  /* () -> u8: 1 when the match is over (not sudden death) */
#define SO_FN_PIA_OVER 0x71016b9520ull  /* (pia_mgr, over) */
#define SO_FN_STEP_END 0x71016cced0ull  /* (self, kind): transitions to state 6 and calls scene callback */
#define SO_STATION 16344ull          /* its per-station part */
#define SO_ENTRY 54                  /* one frame of one station: +0 number, +2 kind, +5 pads, +10 the pads, then the check */
#define SO_KEEP 1024                 /* frames kept by number (a power of two) */
#define SO_RX 256                    /* host-side receive staging ring per player (power of two) */
#define SO_PKT_MAX_FRAMES 40         /* frames per 0x81 packet (~976 B for 1 local pad, well under 1 MTU) */
#define SO_FRAME (1000.0 / 60)
#define SO_SPARE 1.5                 /* (frames: how early this game's pads are to be there: solo_pace) */
#define SO_AUTO_FELT 4               /* (solo_auto: up to here the others' pads are to be on time, above a frame late will do) */
#define SO_AUTO_LATE 0.6             /* (frames late on average, a few seconds long: one more) */
#define SO_AUTO_EARLY 0.9            /* (frames early, SO.auto_calm seconds long: one less, which leaves them about on time) */
#define SO_AUTO_N 160                /* (the seconds kept) */
#define SO_FAR 1000000000000000ll    /* (ns: a last send this far ahead: nothing is due) */
static volatile LONG solo_packets;             /* (rb_solo_packet: from the first such fight on) */
static volatile LONG64 solo_packets_on;
static struct { u64 at; u16 id; int over; } solo_pk[64];
static SRWLOCK solo_pk_lock = SRWLOCK_INIT;
static SRWLOCK solo_hle_lock = SRWLOCK_INIT;
int online_delay_setting(void);      /* (hle_online_delay.c: -1 auto) */
int online_delay_gen(void);          /* (hle_online_delay.c: bumped on menu edits) */
int online_gn_match_now(void);

static struct {
    u64 self;
    u32 base;
    int own_station, n;
    int idx[8];                              /* the game's player slot -> hle_rb_net.c's player, -1: none */
    int slot[RBN_PLAYERS], station[RBN_PLAYERS], nth[RBN_PLAYERS];   /* ... and back; its station, the how-manieth there */
    int e, e_want, e_game;                   /* the own delay now, wanted, and what the game's own comes to */
    int set_last, set_gen;                   /* the last online_delay_setting() seen, and menu generation */
    int sent;                                /* (after the fight) own pads sent for frames to come */
    int tail;                                /* the fight is over: the frames it ran are still to be released */
    int hold_end, hold_io; double hold_t0;   /* no new frame: the fight looks over on guesses; a thread's event waits */
    int saw_match, no_match, pre;               /* the lockstep was in this match; not played here after all; copies taken before GO! */
    int rolled_same;                         /* rb_solo_handler rolled back to solo_done (skip duplicate solo_frame) */
    /* host-side lockstep HLE (SSBU_RB_SOLO_HLE=1, default on) */
    int hle, hle_active, hle_tail, hle_tail_end_sent, hle_reading_pad;
    u8 match_gen, hdr_flag29, quiet_was; int quiet_marked;
    int own_n, own_slots[8];
    u32 hle_ref_key, hle_end_key;
    u8 own_e[SO_KEEP][SO_ENTRY]; u32 own_e_key[SO_KEEP], own_e_chk[SO_KEEP];
    struct { u32 key; u64 pad; u32 check; u8 kind; } rx[RBN_PLAYERS][SO_RX];
    u32 rx_max[RBN_PLAYERS], rx_min_dirty[RBN_PLAYERS]; int rx_dirty;
    u32 remote_used[16]; u16 remote_used_raw[16]; int remote_used_have[16];
    double last_heard_ms[16]; u32 remote_ended[16];
    u64 ping_tok[16]; double ping_ms[16]; u16 ping_seen[16]; u32 ping_seq;
    double ping_win[16][8]; u32 ping_win_n[16];
    double last_send_ms, last_ping_ms;
    long long hle_tx, hle_rx, hle_pongs;
    double sent_ms[SO_KEEP]; u32 sent_key[SO_KEEP], sent_new;
    u32 rng[SO_KEEP], rng_key[SO_KEEP], cmp_key[SO_KEEP]; u8 cmp_mask[SO_KEEP];
    long long cmp_ok, cmp_bad; u32 cmp_first_bad;
    u32 put[SO_KEEP], put_key[SO_KEEP], put_low[SO_KEEP], put_at[SO_KEEP]; int put_bad, apart;   /* this game's checks as given to the lockstep, and when */
    struct { u32 key, val, at_done, low, bad; int fast; long long refused; } wr[64]; u32 wr_n;
    /* solo_pace */
    double q_min[16], q_sum[16]; int q_n[16]; u32 acked[16], mark;   /* pads sent after `mark`: how long until they were used */
    double o_sum; int o_n;                   /* how many frames ahead the others' pads were here */
    int drops, dropped_at, fast; double turn, gain;   /* frames of own delay to leave out; of the pace to make good (+) or give back */
    double early, jitter, here; int lead_said;       /* (the log's: frames this game's pads are early there, jitter, theirs here) */
    double wait_ms[8]; int wait_n;
    double last_wait_ep_ms, last_bump_ms;
    /* solo_auto: how many frames late the others' pads were at each frame run: this second's, and the seconds' since the
     * delay last changed */
    double late_sum, late_s[SO_AUTO_N], late; int late_n, late_k, auto_calm; double auto_from_ms, auto_down_ms, auto_jit;
    long long waits, waits_s, rolled, frames, refused; int deep_s, waiting;
    double t0, t_line, stood_t0, stood_ms; long long shown;   /* (stood_ms: how long it stood still in all) */
    volatile int trip[16];                   /* (ms, -1 not known: solo_ping_view) */
    double trip_est[16];                     /* host-side smoothed RTT (ms, <= 0: unknown), immune to rollback rewinds */
    double trip_jit[16];                     /* host-side smoothed RTT jitter spread (ms, 2nd-max - min of ping_win) */
    double last_load_ms, wait_end_ms;        /* last rollback load, and last time SO.waiting cleared */
    u32 sync_last_used; int sync_stale;      /* newest remote `used` seen by solo_sync, and frames since it moved */
    FILE *trace;                             /* (SSBU_RB_SOLO_TRACE: per-frame pace trace for replay) */
    int ab_sec, ab_mode, ab_seg;             /* (SSBU_RB_SOLO_AB: in-match ABBA toggle between patched and solo_sync) */
    u32 ab_t0; long long ab_rb0, ab_w0, ab_co0, ab_d11_0;
    double ab_e_sum, ab_e_min, ab_h_sum; int ab_n, ab_rec;
} SO;

#define SO_RAW 128                   /* (frames of the others kept as they came: solo_refill) */
static struct { u32 key; u8 e[SO_ENTRY]; } solo_raw[RBN_PLAYERS][SO_RAW];

static int solo_on(void) {
    static int on = -1;
    if (on < 0) { const char *e = getenv("SSBU_RB_SOLO"); on = !(e && *e == '0'); }
    return on && rb_on && net_mode == 2 && net_online;
}
static int solo_hle_on(void) {
    static int on = -1;
    if (on < 0) { const char *e = getenv("SSBU_RB_SOLO_HLE"); on = !(e && *e == '0'); }
    return on;
}
static int solo_take_rolled_same(void) { int v = SO.rolled_same; SO.rolled_same = 0; if (v) SO.hold_io = 0; return v; }
/* (hle_online_delay.c) a match on the game's own netcode is played with rollback here: its delay stays the game's */
int rb_solo_on(void) { return solo_on(); }
static u64 solo_step_object(void) { u64 p = ld64(SO_STEP); return p ? ld64(p + 8) : 0; }
static u64 solo_pia_mgr(void) { u64 r = ld64(SO_PIA_ROOT), o = r ? ld64(r + 8) : 0; return o ? ld64(o + 136) : 0; }
static u64 solo_slot_at(u64 self, int slot) { return self + 0x40000 + 38088 + 8ull * (u64)slot; }
static u32 solo_key_of(u16 number) { return solo_done + (u32)(i32)(i16)(number - (u16)(SO.base + solo_done)); }
static u32 solo_hle_key_of(u16 number) { u32 ref = SO.hle_ref_key; return ref + (u32)(i32)(i16)(number - (u16)(SO.base + ref)); }
static u32 solo_pad_bytes(u8 n_pads) { return n_pads ? ((u32)n_pads * 17u >> 2) + 1u : 0u; }
static u32 solo_entry_stride(u8 n_pads) { return 18u + solo_pad_bytes(n_pads); }
static u32 solo_entry_copy_len(u8 n_pads) { return n_pads >= 8 ? 54u : 53u - (((8u - (u32)n_pads) * 34u) >> 3); }
/* pack an outgoing lockstep frame entry identically to main+0x16d8438..0x16d8630 */
static void solo_pack_entry(u8 e[SO_ENTRY], u16 fnum, u8 kind, u16 code, int n_pads, const u64 *pads, u32 check, u32 mask) {
    memset(e, 0, SO_ENTRY);
    memcpy(e, &fnum, 2);
    e[2] = kind;
    if (kind == 6) { e[3] = (u8)(code >> 8); e[4] = (u8)code; }
    if (n_pads > 8) n_pads = 8;
    e[5] = (u8)n_pads;
    for (int j = 0; j < n_pads; j++) {
        u64 b34 = ((pads[j] >> 32) & 0xffffull) | ((pads[j] & 0x3ffffull) << 16);
        size_t off = 10u + ((size_t)(j * 17) >> 2);
        int sh = (j * 34) & 6;
        u64 cur;
        memcpy(&cur, e + off, 8);
        cur |= b34 << sh;
        memcpy(e + off, &cur, 8);
    }
    if (check) {
        u32 w[2] = {check, mask};
        memcpy(e + 10u + solo_pad_bytes((u8)n_pads), w, 8);
    }
}
/* pack a 0x81 wire packet identically to main+0x16cdb30, returning total wire bytes (0 if no frames found) */
static u32 solo_build_pkt(u8 *dst, size_t cap, u64 ping_tok, u16 ack_next, u8 flag29, u8 flags, u8 match_gen,
                          u32 from_key, u32 to_key) {
    if (cap < 16 + SO_ENTRY || to_key < from_key) return 0;
    memset(dst, 0, 16);
    u32 count = 0, total = 16, pos = 16;
    for (u32 k = from_key; k <= to_key && count < SO_PKT_MAX_FRAMES; k++) {
        u32 sl = k & (SO_KEEP - 1);
        if (SO.own_e_key[sl] != k) continue;
        u8 np = SO.own_e[sl][5];
        if (np > 8) continue;
        u32 stride = solo_entry_stride(np), clen = solo_entry_copy_len(np);
        if (pos + SO_ENTRY > cap || total + clen > cap) break;
        memcpy(dst + pos, SO.own_e[sl], SO_ENTRY);
        pos += stride;
        total += clen;
        count++;
    }
    if (!count) return 0;
    memcpy(dst, &ping_tok, 8);
    memcpy(dst + 8, &ack_next, 2);
    dst[10] = flag29;
    dst[11] = (u8)count;
    dst[12] = flags;
    dst[13] = match_gen;
    return total > (u32)cap ? (u32)cap : total;
}
/* one of a station's frames: the j-th pad there, as the game takes it out (18 bits of buttons, the stick's two bytes) */
static u64 solo_entry_pad(const u8 *e, int j) {
    u64 v;
    if (j >= e[5] || j > 7) return 0;
    memcpy(&v, e + 10 + ((j * 17) >> 2), 8);
    v >>= (j * 34) & 6;
    return ((v >> 16) & 0x3ffff) | (v & 0xffff) << 32;
}
static size_t solo_entry_check(const u8 *e) { return 10 + (e[5] ? ((e[5] * 17u) >> 2) + 1 : 0); }
static int solo_known(int i, u32 key) { return SO.station[i] == SO.own_station && i == solo_own ? rbn_local_newest() >= key : rbn_gone_known(i) || rbn_remote_newest(i) >= key; }
static int solo_known_all(u32 key) { for (int i = 0; i < SO.n; i++) if (!solo_known(i, key)) return 0; return 1; }
static int solo_known_own(u32 key) { for (int i = 0; i < SO.n; i++) if (SO.station[i] == SO.own_station && !solo_known(i, key)) return 0; return 1; }
static void solo_feed(int i, u32 key, u64 pad) {
    RbnPad p = {0};
    p.buttons = pad;
    if (i != solo_own) rbn_remote(i, key, p);
    else if (key == rbn_local_newest() + 1) rbn_local(key, p);
}
/* a station's two rings, the frames not yet released and those that were: +0 size, +8 count, +16 first, +32 data */
static void solo_take_ring(u64 ring, int station, u32 known) {
    u64 size = ld64(ring), n = ld64(ring + 8), first = ld64(ring + 16), data = ld64(ring + 32);
    if (!size || size > 1024 || n > size || !data) return;
    u64 from = n;
    while (from > 0) {   /* (the newest last: back to the first one not known) */
        u32 key = solo_key_of(ld16(data + SO_ENTRY * ((first + from - 1) % size)));
        if ((i32)(key - known) <= 0) break;
        from--;
    }
    for (u64 k = from; k < n; k++) {
        u8 e[SO_ENTRY];
        memcpy(e, P(u8, data + SO_ENTRY * ((first + k) % size)), SO_ENTRY);
        u16 number; memcpy(&number, e, 2);
        u32 key = solo_key_of(number);
        if (key < 2 || key > solo_done + RBN_RING / 2) continue;
        for (int i = 0; i < SO.n; i++)
            if (SO.station[i] == station) {
                solo_feed(i, key, solo_entry_pad(e, SO.nth[i]));
                if (i != solo_own && !SO.nth[i]) { solo_raw[i][key % SO_RAW].key = key; memcpy(solo_raw[i][key % SO_RAW].e, e, SO_ENTRY); }
            }
    }
}
/* (after a load) the frames that came since that state was saved: back in their station's ring, sorted, as the game's own
 * receiver (main+0x16cb360) keeps them. Without this the lockstep had to wait until the other game sent them again */
static void solo_refill(u64 self) {
    static u8 all[SO_RAW][SO_ENTRY];
    for (int i = 0; i < SO.n; i++) {
        int s = SO.station[i];
        if (SO.nth[i] || s == SO.own_station) continue;
        u64 ring = self + SO_STATION * (u64)s + 45296, size = ld64(ring), n = ld64(ring + 8), first = ld64(ring + 16), data = ld64(ring + 32);
        if (!size || size > 1024 || n > size || !data) continue;
        u32 key = solo_key_of(ld16(self + 2)), end = rbn_remote_newest(i);
        u64 m = 0, k = 0;
        for (u32 left = SO_RAW; left && m < SO_RAW && m + 1 < size && ((i32)(end - key) >= 0 || k < n); key++, left--) {
            u64 at = data + SO_ENTRY * ((first + k) % size);
            if (k < n && (i32)(solo_key_of(ld16(at)) - key) <= 0) { memcpy(all[m++], P(u8, at), SO_ENTRY); k++; }
            else if (solo_raw[i][key % SO_RAW].key == key) memcpy(all[m++], solo_raw[i][key % SO_RAW].e, SO_ENTRY);
        }
        if (k < n || m <= n) continue;   /* (nothing to add) */
        for (u64 j = 0; j < m; j++) memcpy(G2W(data + SO_ENTRY * ((first + j) % size), SO_ENTRY), all[j], SO_ENTRY);
        st64(ring + 24, (first + m - 1) % size);
        st64(ring + 8, m);
    }
}
/* every pad come (and this game's own ones read) since the last look */
static void solo_take(u64 self, int own) {
    for (int i = 0; i < SO.n; i++) {
        int s = SO.station[i];
        if (SO.nth[i] || (s == SO.own_station) != own) continue;   /* (a station once) */
        u64 st = self + SO_STATION * (u64)s;
        u32 known = i == solo_own ? rbn_local_newest() : rbn_remote_newest(i);
        solo_take_ring(st + 38768, s, known);
        solo_take_ring(st + 45296, s, known);
    }
}
/* the pads the game's release put in its handler's queues for frames this fight already ran: out, as the handler does it */
static void solo_trim(u64 pc) {
    u16 next = ld16(SO.self + 2), to = (u16)(SO.base + solo_done + 1);
    u8 mask = ld8(pc + 13);
    for (int p = 0; p < 8; p++) {
        u64 q = pc + 768 + 72ull * (u64)p;
        if (!(mask >> p & 1)) continue;
        while (ld64(q + 8) && (i16)((u16)(next - ld64(q + 8)) - to) < 0) {
            u64 n = ld64(q + 8), size = ld64(q);
            if (n >= 2 && size) st64(q + 16, (ld64(q + 16) + 1) % size);
            st64(q + 8, n - 1);
        }
    }
}
static u32 solo_rng_now(void) {   /* as the release makes it */
    u64 a = ld64(SO_RNG), b = a ? ld64(a) : 0, at = b ? ld64(b) : 0, end = b ? ld64(b + 8) : 0;
    u32 x = 0;
    for (int k = 0; at && at < end && k < 32; k++, at += 20) x ^= ld32(at + 12);
    return x;
}

static void solo_window(void) { for (int s = 0; s < 16; s++) { SO.q_min[s] = 1e9; SO.q_sum[s] = 0; SO.q_n[s] = 0; } SO.o_sum = 0; SO.o_n = 0; }

/* ---- a match's course ---- */
static void solo_disarm(void) {
    if (SO.pre) { SO.pre = 0; sm_pre_reset(); dcd_pre_drop("a match given up"); }
    solo_armed = 0; SO.saw_match = 0;
}
static void solo_arm(const char *why) {
    if (!solo_on()) return;
    solo_armed = 1; SO.saw_match = 0; SO.pre = 1; SO.tail = 0;
    net_pre_reset();
    fprintf(stderr, "[rb] solo: %s: rollback here alone, beside the game's own netcode (SSBU_RB_SOLO)\n", why);
}
static void solo_end(const char *why) {
    if (!solo_live) return;
    solo_live = 0; SO.tail = SO.sent = 1; SO.hold_end = SO.hold_io = 0; SO.rolled_same = 0;
    if (SO.hle) { SO.hle_tail = 1; SO.hle_tail_end_sent = 0; }
    net_done = 1;
    double s = (now_ms() - SO.t0) / 1000;
    char hist[200] = ""; size_t k = 0;
    for (int d = 1; d < 16; d++) if (net_depth[d]) k += (size_t)snprintf(hist + k, sizeof hist - k, " %d:%lld", d, net_depth[d]);
    fprintf(stderr, "[rb] solo: the fight is over (%s%s): %u frames in %.1f s, %lld refreshes stood still for the other player's pads (%.0f ms in all); %lld rollbacks, by frames run again:%s; "
            "own delay %d (the game's own: %d); checks alike with the other games: %lld, DIFFERENT: %lld, put_bad: %d, refused: %lld, apart: %d%s; hle tx %lld rx %lld pongs %lld\n",
            why, SO.hle ? ", HLE" : "", solo_done - 1, s, SO.waits, SO.stood_ms, net_rollbacks, hist[0] ? hist : " none",
            SO.e, SO.e_game, SO.cmp_ok, SO.cmp_bad, SO.put_bad, SO.refused, SO.apart, SO.cmp_bad ? " (the games went apart)" : "",
            SO.hle_tx, SO.hle_rx, SO.hle_pongs);
    fprintf(stderr, "[rb] solo: net check: %lld frames hashed again after a rollback with their pads all real, %lld of them DIFFERENT\n", net_again, net_again_bad);
    if (SO.cmp_bad) fprintf(stderr, "[rb] solo: the first different one at frame %u\n", SO.cmp_first_bad);
    if (SO.trace) { fclose(SO.trace); SO.trace = NULL; }
    { void net_rb_counts_report(void); net_rb_counts_report(); }
}
/* the fight running now is the practice one of the search: the match found has no lockstep of its own yet */
static int solo_idle_fight(void) {
    u64 self = solo_step_object();
    return !SO.saw_match && !online_gn_match_now() && (!self || ld8(self + 98) != 4);
}
static double solo_trip_raw(int station);
static double solo_trip(int station);
static int solo_auto_least(void) { return SO.n > 2 ? 3 : 2; }
/* Auto's first delay. This game runs so far ahead that its pads are SO_SPARE frames early at the other: trip / 2 + SO_SPARE -
 * own delay frames. The other's pads take trip / 2 and are for the game's own delay later, so they are here on time with an
 * own delay of trip + SO_SPARE - the game's. With more than one other game the latest one counts: one more. */
static int solo_auto_start(double trip) {
    int e = (int)(trip / SO_FRAME + SO_SPARE - (SO.e_game - 1) + 0.999) + (SO.n > 2);   /* (rounded up) */
    if (e > SO_AUTO_FELT) e = e - 1 > SO_AUTO_FELT ? e - 1 : SO_AUTO_FELT;
    if (e < solo_auto_least()) e = solo_auto_least();
    return e > SO.e_game ? SO.e_game : e;
}
static void solo_auto_reset(double from) { SO.late_sum = 0; SO.late_n = SO.late_k = 0; SO.auto_from_ms = from; }
static int solo_delay_target(int set) {
    double trip = -1;
    for (int s = 0; s < 16; s++) { double t = solo_trip(s); if (t > trip) trip = t; }
    if (trip <= 0) { u32 worst = ld32(SO.self + 20); float ms; memcpy(&ms, &worst, 4); trip = ms > 0 && ms < 2000 ? ms : 0; }
    if (trip >= 2000) trip = 0;
    if (set < 0) return solo_auto_start(trip);
    int want = set < 1 ? 1 : set;
    int least = (int)(trip / SO_FRAME + SO_SPARE + 0.999) - SO.e_game - 6;
    if (want < least) want = least;
    if (want > SO.e_game) want = SO.e_game;
    return want;
}
/* GO!: this fight's players and numbers. 1: played with rollback here */
static int solo_begin(void) {
    u64 self = solo_step_object(), pc = ld64(PAD_FRAME_CTRL);
    const char *no = NULL;
    if (!self || !pc) no = "no lockstep";
    else if (ld8(self + 98) != 4 || ld8(self) || ld8(self + 99)) no = "the lockstep is not in a match";
    else if (ld32(pc + 8) != 1) no = "its pads do not come from the lockstep";
    else if (ld8(self + 1) > 15) no = "this game has no station";
    if (!no) {
        SO.self = self; SO.own_station = ld8(self + 1); SO.n = 0; solo_own = -1; SO.own_n = 0;
        int other = 0, count[16] = {0};
        for (int s = 0; s < 8; s++) {
            SO.idx[s] = -1;
            u8 st = ld8(solo_slot_at(self, s)), kind = ld8(solo_slot_at(self, s) + 1);
            if (kind != 1 || st > 15) continue;
            if (SO.n == RBN_PLAYERS) { no = "too many players"; break; }
            int i = SO.n++;
            SO.idx[s] = i; SO.slot[i] = s; SO.station[i] = st; SO.nth[i] = count[st]++;
            if (st == SO.own_station) {
                if (solo_own < 0) solo_own = i;
                if (SO.own_n < 8) SO.own_slots[SO.own_n++] = s;
            } else other++;
        }
        if (no) ;
        else if (solo_own < 0) no = "this game plays nobody";
        else if (!other) no = "no other game plays";
    }
    if (no) {
        fprintf(stderr, "[rb] solo: not this fight: %s\n", no);
        return 0;
    }
    u8 mask = ld8(pc + 13); u64 queued = 3;
    for (int p = 0; p < 8; p++) if (mask >> p & 1) { u64 n = ld64(pc + 776 + 72ull * (u64)p); if (n < queued) queued = n; }
    solo_done = 1;
    SO.base = (u32)(u16)(ld16(self + 2) - queued) - 2;   /* (the next frame to run is 2) */
    /* the own delay: the menu's number, or 2 (3 for 3+ players); more where the round trip leaves more frames to guess */
    u32 worst = ld32(self + 20); float trip; memcpy(&trip, &worst, 4);
    for (int s = 0; s < 16; s++) SO.trip_est[s] = solo_trip_raw(s);
    for (int i = 0; i < SO.n; i++) {
        int s = SO.station[i];
        if (s != SO.own_station && s >= 0 && s < 16 && SO.trip_est[s] <= 0 && trip > 0 && trip < 2000) SO.trip_est[s] = trip;
    }
    SO.last_load_ms = 0; SO.wait_end_ms = 0; SO.sync_last_used = 0; SO.sync_stale = 0; SO.rolled_same = 0;
    SO.hle = solo_hle_on() && ld64(self + 40) != 0;
    SO.hle_tail = 0; SO.hle_tail_end_sent = 0; SO.hle_reading_pad = 0; SO.hle_end_key = 0;
    SO.match_gen = ld8(self + 68); SO.hdr_flag29 = ld8(self + 29);
    SO.hle_ref_key = 1; SO.last_send_ms = 0; SO.last_ping_ms = 0; SO.ping_seq = 0;
    SO.hle_tx = SO.hle_rx = SO.hle_pongs = 0;
    memset(SO.own_e_key, 0, sizeof SO.own_e_key); memset(SO.own_e_chk, 0, sizeof SO.own_e_chk);
    memset(SO.ping_tok, 0, sizeof SO.ping_tok); memset(SO.ping_ms, 0, sizeof SO.ping_ms); memset(SO.ping_seen, 0, sizeof SO.ping_seen);
    memset(SO.ping_win, 0, sizeof SO.ping_win); memset(SO.ping_win_n, 0, sizeof SO.ping_win_n); memset(SO.trip_jit, 0, sizeof SO.trip_jit);
    AcquireSRWLockExclusive(&solo_hle_lock);
    memset(SO.rx, 0, sizeof SO.rx); memset(SO.rx_max, 0, sizeof SO.rx_max);
    for (int i = 0; i < RBN_PLAYERS; i++) SO.rx_min_dirty[i] = ~0u;
    SO.rx_dirty = 0;
    for (int s = 0; s < 16; s++) {
        u16 u = ld16(self + SO_STATION * (u64)s + 38728);
        SO.remote_used_raw[s] = u;
        SO.remote_used[s] = solo_key_of(u) > 0 ? solo_key_of(u) - 1 : 0;
        SO.remote_used_have[s] = 1;
        SO.last_heard_ms[s] = now_ms();
        SO.remote_ended[s] = 0;
    }
    SO.hle_active = SO.hle;
    ReleaseSRWLockExclusive(&solo_hle_lock);
    if (SO.hle) {
        SO.quiet_was = ld8(self + 0x3F); SO.quiet_marked = 1;
        st8(self + 0x3F, 1);   /* (host lockstep HLE owns state 4: keep Smash's 31 s quiet check off until state 6) */
    } else {
        SO.quiet_marked = 0;
    }
    int set = online_delay_setting();
    const char *ev = getenv("SSBU_RB_OWN_DELAY");
    if (ev && *ev) set = *ev >= '0' && *ev <= '9' ? atoi(ev) : -1;
    SO.e_game = ld8(self + 65) + 1;
    SO.e_want = solo_delay_target(set);
    SO.e = SO.e_game;
    SO.set_last = set; SO.set_gen = online_delay_gen();
    net_own_delay = SO.e; net_own_fixed = set >= 0;
    InterlockedIncrement(&rb_ping_gen);
    SO.tail = SO.sent = SO.hold_end = SO.hold_io = 0; SO.pre = 0;
    SO.sent_new = 0;
    memset(solo_raw, 0, sizeof solo_raw); solo_loaded = 0;
    memset(SO.sent_key, 0, sizeof SO.sent_key); memset(SO.rng_key, 0, sizeof SO.rng_key); memset(SO.cmp_key, 0, sizeof SO.cmp_key); memset(SO.cmp_mask, 0, sizeof SO.cmp_mask);
    memset(SO.put_key, 0, sizeof SO.put_key); SO.put_bad = SO.apart = 0; SO.wr_n = 0; memset(SO.wr, 0, sizeof SO.wr);
    SO.cmp_ok = SO.cmp_bad = 0; SO.cmp_first_bad = 0;
    SO.gain = SO.turn = SO.early = SO.jitter = SO.here = 0; SO.drops = SO.dropped_at = SO.fast = SO.lead_said = 0; SO.wait_n = 0;
    SO.last_wait_ep_ms = SO.last_bump_ms = 0;
    SO.auto_calm = 30; SO.auto_down_ms = SO.auto_jit = 0; SO.late = 0; solo_auto_reset(0);
    for (int s = 0; s < 16; s++) { SO.acked[s] = 0; SO.trip[s] = -1; }
    SO.mark = 1; solo_window();
    { const char *tp = getenv("SSBU_RB_SOLO_TRACE"); if (SO.trace) { fclose(SO.trace); SO.trace = NULL; } if (tp && *tp) SO.trace = fopen(tp, "w"); }
    { const char *ab = getenv("SSBU_RB_SOLO_AB"); SO.ab_sec = ab && *ab ? atoi(ab) : 0; SO.ab_mode = 0; SO.ab_seg = 0; SO.ab_t0 = 0; SO.ab_rec = 0; }
    SO.waits = SO.waits_s = SO.rolled = SO.frames = SO.refused = 0; SO.deep_s = SO.waiting = 0; SO.shown = 0; SO.stood_ms = 0; SO.t0 = SO.t_line = now_ms();
    AcquireSRWLockExclusive(&solo_pk_lock);
    memset(solo_pk, 0, sizeof solo_pk);
    ReleaseSRWLockExclusive(&solo_pk_lock);
    solo_live = 1; solo_packets = 1;
    fprintf(stderr, "[rb] solo: GO!%s: %d players, this game's station %d plays slot %d; the lockstep at %u, %llu frames queued; round trip %.0f ms; the game's input delay %d, "
            "this game's own %d (%s): it runs up to %d frames ahead\n", SO.hle ? " (host HLE)" : "", SO.n, SO.own_station, SO.slot[solo_own] + 1, ld16(self + 2), (unsigned long long)queued, trip,
            SO.e_game - 1, SO.e_want, set >= 0 ? "the setting" : "auto", SO.e_game - SO.e_want);
    return 1;
}
/* (net_step, the fight's first safe point) the queues reset: what the lockstep already holds */
static void solo_seed(void) {
    for (int i = 0; i < SO.n; i++) solo_feed(i, 1, 0);
    u64 pc = ld64(PAD_FRAME_CTRL);
    u16 next = ld16(SO.self + 2);
    for (int i = 0; i < SO.n; i++) {
        u64 q = pc + 768 + 72ull * (u64)SO.slot[i], size = ld64(q), n = ld64(q + 8), first = ld64(q + 16), data = ld64(q + 32);
        if (!size || n > size || !data) continue;
        for (u64 k = 0; k < n; k++) solo_feed(i, solo_key_of((u16)(next - n + k)), ld64(data + 8 * ((first + k) % size)));
    }
    solo_take(SO.self, 0); solo_take(SO.self, 1);
    if (SO.hle) {
        /* copy any pre-GO own entries from guest rings, then synthesize any remaining keys 1..rbn_local_newest() */
        u64 st = SO.self + SO_STATION * (u64)SO.own_station;
        for (int part = 0; part < 2; part++) {
            u64 ring = st + (part ? 45296 : 38768), size = ld64(ring), n = ld64(ring + 8), first = ld64(ring + 16), data = ld64(ring + 32);
            if (!size || size > 1024 || n > size || !data) continue;
            for (u64 j = 0; j < n; j++) {
                u8 e[SO_ENTRY]; memcpy(e, P(u8, data + SO_ENTRY * ((first + j) % size)), SO_ENTRY);
                u16 fnum; memcpy(&fnum, e, 2);
                u32 k = solo_key_of(fnum);
                if (k >= 1 && k <= rbn_local_newest() + 32) {
                    u32 sl = k & (SO_KEEP - 1);
                    memcpy(SO.own_e[sl], e, SO_ENTRY); SO.own_e_key[sl] = k;
                }
            }
        }
        u32 nw = rbn_local_newest();
        for (u32 k = 1; k <= nw; k++) {
            u32 sl = k & (SO_KEEP - 1);
            if (SO.own_e_key[sl] == k) continue;
            u64 pads[8] = {0};
            for (int j = 0; j < SO.own_n; j++) {
                int pi = SO.idx[SO.own_slots[j]];
                pads[j] = pi >= 0 ? rbn_get(pi, k, NULL).buttons : 0;
            }
            solo_pack_entry(SO.own_e[sl], (u16)(SO.base + k), 0, 0, SO.own_n, pads, 0, 0);
            SO.own_e_key[sl] = k;
        }
    }
    SO.mark = SO.sent_new = rbn_local_newest();   /* (sent before: when, is not known) */
}
/* (safe_point) is a fight played here now? on: the fight's flag. A fight that ended on a guessed frame is over only once
 * the pads are real: until then no new frame runs, and the flag comes back if the end was a wrong guess's */
static int solo_fight(int on) {
    if (!solo_live) {
        if (!on || !solo_armed) return 0;
        if (solo_idle_fight()) return 0;
        if (solo_begin()) return 1;
        solo_disarm(); SO.no_match = 1;
        return 0;
    }
    if (on) { SO.hold_end = 0; return 1; }
    if (rb_fast > 0) return 1;
    if (!SO.hold_end) { SO.hold_end = 1; SO.hold_t0 = now_ms(); }
    u32 bad = rbn_peek_mismatch();
    int real = solo_known_all(solo_done) && !(bad && bad <= solo_done);
    if (!real && now_ms() - SO.hold_t0 < 2000) return 1;
    solo_end(real ? "its last pads real" : "its last pads never came");
    return 0;
}
static void solo_hle_stop(u64 self) {
    if (SO.quiet_marked && self && self == SO.self) {
        st8(self + 0x3F, SO.quiet_was);
        SO.quiet_marked = 0;
    }
    SO.hle_tail = 0; SO.hle_tail_end_sent = 0; SO.tail = 0; SO.sent = 0;
    AcquireSRWLockExclusive(&solo_hle_lock);
    SO.hle_active = 0;
    ReleaseSRWLockExclusive(&solo_hle_lock);
}
/* (savestates, outside fights) a rematch has no set-up of its own; a match that is over is no longer waited for */
static void solo_idle(void) {
    int m = online_gn_match_now();
    if (m) SO.saw_match = 1; else SO.no_match = 0;
    if (solo_armed && SO.saw_match && !m) solo_disarm();
    else if (!solo_armed && m && !SO.no_match && !SO.tail && solo_on()) { solo_arm("a match with no set-up of its own"); SO.saw_match = 1; }
    if (!m) { if (SO.hle_active || SO.hle_tail) solo_hle_stop(SO.self); SO.tail = SO.sent = 0; }
    if (SO.pre && pre_frames > 3 * 3600) { SO.pre = 0; sm_pre_reset(); }   /* (3 minutes and no fight) */
}

/* (the lockstep found a check of another game's unlike this game's own: which) */
static void solo_apart(u64 self) {
    SO.apart = 1;
    fprintf(stderr, "[rb] solo: the lockstep found the games apart (this game at frame %u, the lockstep at %u, pads known up to %u, %d frames still run again): frame, check of each station, this game's record\n",
            solo_done, solo_key_of(ld16(self + 2)), net_remote_low(), rb_fast);
    fprintf(stderr, "[rb] solo: apart diag: cmp_ok=%lld cmp_bad=%lld put_bad=%d refused=%lld wr_n=%u\n", SO.cmp_ok, SO.cmp_bad, SO.put_bad, SO.refused, SO.wr_n);
    for (u32 j = SO.wr_n > 20 ? SO.wr_n - 20 : 0; j < SO.wr_n; j++) {
        u32 wi = j & 63, sl = SO.wr[wi].key & (SO_KEEP - 1);
        fprintf(stderr, "[rb]   wr frame %u: put=%08x rng_now=%08x(key %u) at_done=%u low=%u bad=%u fast=%d refused=%lld%s\n",
                SO.wr[wi].key, SO.wr[wi].val, SO.rng[sl], SO.rng_key[sl], SO.wr[wi].at_done, SO.wr[wi].low, SO.wr[wi].bad, SO.wr[wi].fast, SO.wr[wi].refused,
                SO.rng_key[sl] == SO.wr[wi].key && SO.rng[sl] != SO.wr[wi].val ? " <-- CHANGED" : "");
    }
    for (int i = 0; i < SO.n; i++) {
        int s = SO.station[i];
        if (SO.nth[i]) continue;
        for (int part = 0; part < 2; part++) {
            u64 ring = self + SO_STATION * (u64)s + (part ? 45296 : 38768), size = ld64(ring), n = ld64(ring + 8), first = ld64(ring + 16), data = ld64(ring + 32);
            if (!size || size > 1024 || n > size || !data) continue;
            for (u64 k = 0; k < n; k++) {
                u8 e[SO_ENTRY]; memcpy(e, P(u8, data + SO_ENTRY * ((first + k) % size)), SO_ENTRY);
                u16 number; memcpy(&number, e, 2);
                u32 key = solo_key_of(number), slot = key & (SO_KEEP - 1), check; memcpy(&check, e + solo_entry_check(e), 4);
                if (check) fprintf(stderr, "[rb]   station %d %s frame %u: %08x, record %08x%s%s\n", s, part ? "to come" : "released", key, check, SO.rng_key[slot] == key ? SO.rng[slot] : 0,
                                   SO.put_key[slot] == key ? " (given out)" : "", SO.rng_key[slot] == key && SO.rng[slot] != check ? " <-- not alike" : "");
            }
        }
    }
}

/* ---- host-side lockstep HLE (SSBU_RB_SOLO_HLE=1) ----
 * Replaces Smash's guest state-4 lockstep (0x16d7730 / 0x16d5e50 / 0x16cb360 0x81 & 0x82) with host-side rings,
 * send timers, 24-frame wire packets, and 0x82 ping-echo RTT measurement. Rollback loads can never rewind send
 * timers, drop received frames, or corrupt RTT, while Pia framing/encryption/session setup (states 0..3) and
 * control/disconnect messages (0x83/0x84) stay 100% native. */
static void solo_hle_drain(int check_pia) {
    if (!SO.hle) return;
    if (SO.rx_dirty) {
        AcquireSRWLockExclusive(&solo_hle_lock);
        SO.rx_dirty = 0;
        for (int i = 0; i < SO.n; i++) {
            if (SO.station[i] == SO.own_station || SO.rx_min_dirty[i] == ~0u) continue;
            u32 lo = SO.rx_min_dirty[i], hi = SO.rx_max[i];
            SO.rx_min_dirty[i] = ~0u;
            if (hi < lo) continue;
            if (hi - lo >= SO_RX) lo = hi - SO_RX + 1;
            for (u32 k = lo; k <= hi; k++) {
                u32 sl = k & (SO_RX - 1);
                if (SO.rx[i][sl].key != k) continue;
                solo_feed(i, k, SO.rx[i][sl].pad);
            }
        }
        ReleaseSRWLockExclusive(&solo_hle_lock);
    }
    /* compare incoming confirmed RNG checks against our own recorded SO.rng[] */
    if (solo_live && !rbn_peek_mismatch() && !SO.waiting) {
        u32 low = net_remote_low() + 1, last = low < solo_done ? low : solo_done;
        u32 from = last > 48 ? last - 48 : 3;
        AcquireSRWLockExclusive(&solo_hle_lock);
        for (int i = 0; i < SO.n; i++) {
            if (SO.nth[i] || SO.station[i] == SO.own_station) continue;
            for (u32 k = from; k <= last; k++) {
                u32 rsl = k & (SO_RX - 1), sl = k & (SO_KEEP - 1);
                if (SO.rx[i][rsl].key != k || !SO.rx[i][rsl].check || SO.rng_key[sl] != k) continue;
                if (SO.cmp_key[sl] != k) { SO.cmp_key[sl] = k; SO.cmp_mask[sl] = 0; }
                if (SO.cmp_mask[sl] & (1u << i)) continue;
                SO.cmp_mask[sl] |= (u8)(1u << i);
                u32 theirs = SO.rx[i][rsl].check;
                if (theirs == SO.rng[sl]) SO.cmp_ok++;
                else {
                    if (!SO.cmp_bad++) SO.cmp_first_bad = k;
                    if (SO.cmp_bad <= 5) fprintf(stderr, "[rb] solo: DESYNC: at frame %u player %d's game had other random generators (%08x) than this one (%08x); this game at %u\n",
                                                 k, SO.slot[i] + 1, theirs, SO.rng[sl], solo_done);
                }
            }
        }
        ReleaseSRWLockExclusive(&solo_hle_lock);
    }
    /* detect remote stations dropped by Pia (bit cleared in [pia_mgr + 0xa000]) */
    if (check_pia && solo_live) {
        u64 pia = solo_pia_mgr();
        if (pia) {
            u32 act = ld32(pia + 0xa000);
            if (act) {
                for (int i = 0; i < SO.n; i++) {
                    int s = SO.station[i];
                    if (s == SO.own_station || rbn_gone_after(i)) continue;
                    if (!(act & (1u << s))) {
                        u32 last = rbn_remote_newest(i);
                        fprintf(stderr, "[rb] solo: player %d left the match after frame %u (this game at %u)\n", SO.slot[i] + 1, last, solo_done);
                        rbn_gone(i, last, solo_done);
                    }
                }
            }
        }
    }
}
static void solo_hle_attach_checks(void) {
    if (!SO.hle || !solo_live || rbn_peek_mismatch() || SO.waiting) return;
    u32 low = net_remote_low() + 1, last = low < solo_done ? low : solo_done;
    if (last < 3) return;
    int agreed = SO.cmp_ok >= 20 || SO.cmp_bad;
    if (!agreed) return;
    u32 from = last > 48 ? last - 48 : 3;
    for (u32 k = from; k <= last; k++) {
        u32 sl = k & (SO_KEEP - 1);
        if (SO.rng_key[sl] != k || SO.own_e_key[sl] != k || SO.own_e_chk[sl] == k) continue;
        u32 w[2] = {SO.rng[sl], 1u << SO.own_station};
        memcpy(SO.own_e[sl] + solo_entry_check(SO.own_e[sl]), w, 8);
        SO.own_e_chk[sl] = k;
        if (SO.put_key[sl] != k) {
            SO.put_key[sl] = k; SO.put[sl] = SO.rng[sl]; SO.put_low[sl] = low - 1; SO.put_at[sl] = solo_done;
            u32 wi = SO.wr_n++ & 63; SO.wr[wi].key = k; SO.wr[wi].val = SO.rng[sl]; SO.wr[wi].at_done = solo_done;
            SO.wr[wi].low = low - 1; SO.wr[wi].bad = rbn_peek_mismatch(); SO.wr[wi].fast = rb_fast; SO.wr[wi].refused = SO.refused;
        }
    }
}
static void solo_hle_send(Cpu *c, u64 self, u32 newest, int force) {
    double t = now_ms();
    if (!force && SO.last_send_ms > 0 && t - SO.last_send_ms < 14.0) return;
    u64 buf_va = ld64(self + 40);
    if (!buf_va || newest < 1) return;
    u32 min_used = newest;
    AcquireSRWLockExclusive(&solo_hle_lock);
    for (int i = 0; i < SO.n; i++) {
        int s = SO.station[i];
        if (SO.nth[i] || s == SO.own_station || s < 0 || s >= 16 || rbn_gone_after(i)) continue;
        if (SO.remote_used_have[s] && SO.remote_used[s] < min_used) min_used = SO.remote_used[s];
    }
    int want_ping = SO.last_ping_ms == 0 || t - SO.last_ping_ms >= 200.0;
    u64 ptok = 0;
    if (want_ping) {
        SO.last_ping_ms = t;
        u32 seq = ++SO.ping_seq;
        ptok = ((u64)seq << 32) | 0x4f53534dull;
        SO.ping_tok[seq & 15] = ptok;
        SO.ping_ms[seq & 15] = t;
        SO.ping_seen[seq & 15] = 0;
    }
    ReleaseSRWLockExclusive(&solo_hle_lock);
    /* cover from min_used (minus 4 frames for confirmed RNG checks) up to newest, up to SO_PKT_MAX_FRAMES.
     * Always include newest so normal flow never starves; if a stalled peer is >SO_PKT_MAX_FRAMES behind,
     * send a catch-up packet starting at min_used first and then our latest window up to newest. */
    u32 low = net_remote_low();
    u32 done_hi = solo_done > SO.hle_ref_key ? solo_done : SO.hle_ref_key;
    u32 ack_k = (low < done_hi ? low : done_hi) + 1;
    if (SO.hle_tail && SO.hle_end_key > ack_k) ack_k = SO.hle_end_key;
    u32 from_k = min_used > 4 ? min_used - 4 : 1;
    u32 ranges[2][2]; int nr = 0;
    if (newest >= from_k && newest - from_k + 1 > SO_PKT_MAX_FRAMES) {
        if (newest >= min_used + SO_PKT_MAX_FRAMES) {
            u32 c_from = min_used > 0 ? min_used : 1;
            ranges[nr][0] = c_from; ranges[nr][1] = c_from + SO_PKT_MAX_FRAMES - 1; nr++;
            ranges[nr][0] = newest - 15; ranges[nr][1] = newest; nr++;
        } else {
            ranges[nr][0] = newest - SO_PKT_MAX_FRAMES + 1; ranges[nr][1] = newest; nr++;
        }
    } else {
        ranges[nr][0] = from_k; ranges[nr][1] = newest; nr++;
    }
    u8 pkt[1200];
    for (int r = 0; r < nr; r++) {
        u8 fl = (r == nr - 1 && want_ping) ? 1 : 0;
        u32 plen = solo_build_pkt(pkt, sizeof pkt, fl ? ptok : 0, (u16)(SO.base + ack_k), SO.hdr_flag29, fl, SO.match_gen, ranges[r][0], ranges[r][1]);
        if (!plen) continue;
        memcpy(G2W(buf_va, plen), pkt, plen);
        u64 flag = 0;
        u16 has_rot = ld16(self + 78);
        if (has_rot) flag = ld8(self + 88);
        Cpu saved = *c;
        c->x[0] = self; c->x[1] = 129; c->x[2] = buf_va; c->x[3] = plen; c->x[4] = flag;
        rt_call(c, SO_FN_SEND_PKT);
        *c = saved;
        if (has_rot) {
            u16 cur = ld16(self + 92), lim = ld16(self + 90);
            st16(self + 92, (u16)(cur + 1 >= lim ? 0 : cur + 1));
        }
        SO.hle_tx++;
    }
    SO.last_send_ms = t;
}
/* HLE_WRAP(71016cb360): Pia lockstep receive callback (runs on Pia's receive thread!).
 * Intercepts 0x81 (pad frames + 0x82 ping echo) and 0x82 (host-side sub-ms RTT measurement) while
 * forwarding 0x83 (control/disconnect) and 0x84 (delay) to Smash untouched. */
void rb_solo_recv(Cpu *c, GuestFn *orig) {
    u64 self = c->x[0];
    u32 from_st = (u32)(c->x[1] & 0xff), msg_id = (u32)(c->x[2] & 0xffff);
    u64 desc = c->x[3];
    if (!SO.hle_active || self != SO.self || (msg_id != 129 && msg_id != 130)) { dragoon_wrapped_last(c, 0x71016cb360ull, orig); return; }
    u8 state = ld8(self + 98);
    if (state != 4 && state != 5) { dragoon_wrapped_last(c, 0x71016cb360ull, orig); return; }
    u32 len = desc ? ld32(desc) : 0;
    u64 ptr = desc ? ld64(desc + 8) : 0;
    if (!ptr || len < 16 || from_st >= 16) return;
    if (ld8(self + SO_STATION * (u64)from_st + 38754)) return;   /* ignored station */
    u8 hdr[16];
    memcpy(hdr, P(u8, ptr), 16);
    u16 ack_raw; memcpy(&ack_raw, hdr + 8, 2);
    double t = now_ms();
    if (msg_id == 130) {   /* 0x82 ping echo reply: compute exact host-side RTT (header is our own echoed verbatim; ignore duplicate replies) */
        u64 tok; memcpy(&tok, hdr, 8);
        AcquireSRWLockExclusive(&solo_hle_lock);
        if (SO.hle_active) {
            SO.last_heard_ms[from_st] = t;
            for (int j = 0; j < 16; j++) {
                if (SO.ping_tok[j] == tok && SO.ping_ms[j] > 0) {
                    if (!(SO.ping_seen[j] & (1u << from_st))) {
                        SO.ping_seen[j] |= (u16)(1u << from_st);
                        double rtt = t - SO.ping_ms[j];
                        if (rtt > 0.5 && rtt < 5000.0) {
                            u32 wn = SO.ping_win_n[from_st]++;
                            SO.ping_win[from_st][wn & 7] = rtt;
                            u32 cnt = wn + 1 < 8 ? wn + 1 : 8;
                            double lo = 1e9, hi1 = 0, hi2 = 0;
                            for (u32 q = 0; q < cnt; q++) {
                                double v = SO.ping_win[from_st][q];
                                if (v < lo) lo = v;
                                if (v >= hi1) { hi2 = hi1; hi1 = v; }
                                else if (v > hi2) hi2 = v;
                            }
                            double est = SO.trip_est[from_st];
                            SO.trip_est[from_st] = est > 0 ? est + (lo - est) * (lo < est ? 0.25 : 0.1) : lo;
                            if (cnt >= 4) {
                                double sp = hi2 - lo;
                                double je = SO.trip_jit[from_st];
                                SO.trip_jit[from_st] = je > 0 ? je + (sp - je) * (sp > je ? 0.2 : 0.05) : sp;
                            }
                            SO.hle_pongs++;
                        }
                    }
                    break;
                }
            }
        }
        ReleaseSRWLockExclusive(&solo_hle_lock);
        return;
    }
    /* msg_id == 129 (0x81 pad packet) */
    if (hdr[13] != SO.match_gen) return;
    if (hdr[12] & 1) {   /* peer asked for a 0x82 ping echo: reply outside solo_hle_lock */
        u64 pia = solo_pia_mgr();
        if (pia) {
            Cpu saved = *c;
            c->x[0] = pia; c->x[1] = from_st; c->x[2] = 130; c->x[3] = ptr; c->x[4] = 16; c->x[5] = 0;
            rt_call(c, SO_FN_PIA_SEND);
            *c = saved;
        }
    }
    u32 src = (hdr[12] & 2) ? ((hdr[12] >> 2) & 7u) : from_st;
    u32 count = hdr[11];
    AcquireSRWLockExclusive(&solo_hle_lock);
    if (SO.hle_active) {
        SO.hle_rx++;
        if (!SO.remote_used_have[from_st] || (i16)(ack_raw - SO.remote_used_raw[from_st]) > 0) {
            SO.remote_used_raw[from_st] = ack_raw;
            u32 uk = solo_hle_key_of(ack_raw);
            if (uk > 0) SO.remote_used[from_st] = uk - 1;
            SO.remote_used_have[from_st] = 1;
        }
        SO.last_heard_ms[from_st] = t;
        u32 off = 16;
        for (u32 idx = 0; idx < count && off + 18 <= len; idx++) {
            u8 np = ld8(ptr + off + 5);
            if (np > 8) break;
            u32 stride = solo_entry_stride(np);
            if (off + stride > len) break;
            u8 e[SO_ENTRY] = {0};
            memcpy(e, P(u8, ptr + off), stride);
            off += stride;
            u16 fnum; memcpy(&fnum, e, 2);
            u32 key = solo_hle_key_of(fnum);
            if (key < 2 || key > SO.hle_ref_key + RBN_RING / 2) continue;
            u32 chk = 0;
            memcpy(&chk, e + solo_entry_check(e), 4);
            if (e[2] == 6 && src < 16 && !SO.remote_ended[src]) SO.remote_ended[src] = key;
            for (int i = 0; i < SO.n; i++) {
                if (SO.station[i] != (int)src || SO.station[i] == SO.own_station) continue;
                u32 sl = key & (SO_RX - 1);
                int changed = 0;
                if (SO.rx[i][sl].key != key) {
                    SO.rx[i][sl].key = key;
                    SO.rx[i][sl].pad = solo_entry_pad(e, SO.nth[i]);
                    SO.rx[i][sl].check = chk;
                    SO.rx[i][sl].kind = e[2];
                    changed = 1;
                } else if (chk && !SO.rx[i][sl].check) {
                    SO.rx[i][sl].check = chk;
                    changed = 1;
                }
                if (changed) {
                    if (key > SO.rx_max[i]) SO.rx_max[i] = key;
                    if (key < SO.rx_min_dirty[i]) SO.rx_min_dirty[i] = key;
                    SO.rx_dirty = 1;
                }
            }
        }
    }
    ReleaseSRWLockExclusive(&solo_hle_lock);
}
static int solo_hle_read_own_pad(Cpu *c, u64 self, u32 next_key) {
    u64 pc = ld64(PAD_FRAME_CTRL);
    if (!pc || SO.own_n <= 0) return 0;
    u64 pads[8] = {0};
    for (int j = 0; j < SO.own_n; j++) {
        u64 pad_va = self + 0x40000 + 38152 + 8ull * (u64)j;
        Cpu saved = *c;
        c->x[0] = pc; c->x[1] = pad_va; c->x[2] = (u64)SO.own_slots[j];
        SO.hle_reading_pad = 1;
        rt_call(c, SO_FN_READ_PAD);
        SO.hle_reading_pad = 0;
        *c = saved;
        pads[j] = ld64(pad_va);
        int pi = SO.idx[SO.own_slots[j]];
        if (pi >= 0) solo_feed(pi, next_key, pads[j]);
    }
    u32 sl = next_key & (SO_KEEP - 1);
    solo_pack_entry(SO.own_e[sl], (u16)(SO.base + next_key), 0, 0, SO.own_n, pads, 0, 0);
    SO.own_e_key[sl] = next_key;
    SO.own_e_chk[sl] = 0;
    SO.sent_key[sl] = next_key;
    SO.sent_ms[sl] = now_ms();
    SO.sent_new = next_key;
    return 1;
}
/* HLE_WRAP(71016d7730): replaces Smash's guest lockstep step during state 4 and SO.hle_tail.
 * Returns 1 when handled on the host (caller skips f_71016d7730_orig), 0 to run native guest step. */
int rb_solo_hle_step(Cpu *c, u64 self) {
    if (!SO.hle || self != SO.self) return 0;
    if (!solo_live && !SO.hle_tail) return 0;
    u8 state = ld8(self + 98);
    if (state == 0 || state == 6) {
        if (SO.hle_tail) solo_hle_stop(self);
        return 0;
    }
    if (rb_fast > 0) {
        /* Keep outgoing 0x81 alive across slow catch-ups (when send cadence slips past ~24 ms) so we don't starve
         * a stock lockstep peer, without double-sending on normal fast (<8 ms) catch-ups. */
        if (solo_live) {
            double t = now_ms();
            if (SO.last_send_ms > 0 && t - SO.last_send_ms >= 24.0) {
                u32 nw = rbn_local_newest();
                u32 cap = SO.hle_ref_key + (u32)SO.e + 2u;
                if (!SO.waiting && !SO.hold_end && !SO.hold_io && nw < cap &&
                    SO.sent_key[nw & (SO_KEEP - 1)] == nw && t - SO.sent_ms[nw & (SO_KEEP - 1)] >= SO_FRAME + 4.0)
                    solo_hle_read_own_pad(c, self, nw + 1);
                solo_hle_send(c, self, rbn_local_newest(), 0);
            }
        }
        return 1;
    }
    solo_hle_drain(1);
    if (solo_live) {
        u32 target = solo_done + (u32)SO.e;
        int added = 0;
        for (int k = 0; k < 8 && rbn_local_newest() < target; k++) {
            if (!solo_hle_read_own_pad(c, self, rbn_local_newest() + 1)) break;
            added++;
        }
        solo_hle_attach_checks();
        if (rb_fast <= 0) solo_hle_send(c, self, rbn_local_newest(), added > 0);
        return 1;
    }
    /* SO.hle_tail: fight finished on real pads — finish state 4 -> 5 -> 6 wind-down cleanly on the host */
    if (!ld8(self + 0x5E) && !ld8(self + 0x63)) {
        Cpu saved = *c;
        rt_call(c, SO_FN_IS_OVER);
        u8 over = (u8)(c->x[0] & 0xff);
        *c = saved;
        st8(self + 0x5E, over);
        if (over) {
            u64 pia = solo_pia_mgr();
            if (pia) {
                saved = *c;
                c->x[0] = pia; c->x[1] = over;
                rt_call(c, SO_FN_PIA_OVER);
                *c = saved;
            }
            if (!ld8(self + 0x63)) { st8(self + 0x63, 1); st16(self + 0x64, 0); st16(self + 0x66, 0x1E); }
        }
    }
    u8 end_kind = ld8(self + 0x63);
    if (end_kind) {
        if (!SO.hle_tail_end_sent) {
            u32 ek = rbn_local_newest() + 1;
            u64 zeros[8] = {0};
            u32 sl = ek & (SO_KEEP - 1);
            solo_pack_entry(SO.own_e[sl], (u16)(SO.base + ek), 6, ld16(self + 0x64), SO.own_n, zeros, 0, 0);
            SO.own_e_key[sl] = ek; SO.own_e_chk[sl] = 0;
            SO.hle_end_key = ek;
            SO.hle_tail_end_sent = 1;
            st8(self + 0x62, 5);
            u16 f_end = (u16)(SO.base + ek);
            st16(self + 2, f_end); st16(self + 4, f_end); st16(self + 6, f_end);
        }
        solo_hle_send(c, self, SO.hle_end_key, 0);
        u16 left = ld16(self + 0x66);
        if (left > 0) {
            left--;
            st16(self + 0x66, left);
            if (left == 0) {
                Cpu saved = *c;
                c->x[0] = self; c->x[1] = end_kind;
                rt_call(c, SO_FN_STEP_END);
                *c = saved;
                if (ld8(self + 0x62) == 6) solo_hle_stop(self);
            }
        }
        return 1;
    }
    /* Sudden death / post-fight frames with no end asked yet: keep feeding own pads and sending */
    u32 target = solo_done + (u32)SO.e_game;
    int added = 0;
    for (int k = 0; k < 4 && rbn_local_newest() < target; k++) {
        if (!solo_hle_read_own_pad(c, self, rbn_local_newest() + 1)) break;
        added++;
    }
    solo_hle_send(c, self, rbn_local_newest(), added > 0);
    return 1;
}

/* ---- the game's three calls a frame ---- */
/* main+0x16d5e50, the release: the frames every station sent. One a call; after a load, or late pads, more are due */
int rb_solo_release(Cpu *c, GuestFn *orig) {
    u64 self = c->x[0], pc = ld64(PAD_FRAME_CTRL);
    if (!(solo_live || SO.tail) || self != SO.self || !pc) return 0;
    if (SO.hle && (solo_live || SO.hle_tail)) {
        if (solo_live && solo_loaded) { solo_loaded = 0; SO.last_load_ms = now_ms(); }
        if (rb_fast <= 0) solo_hle_drain(1);
        if (SO.hle_tail && !solo_live && !ld8(self + 0x63)) {
            /* push confirmed post-fight / sudden-death frames to PAD_FRAME_CTRL so native handler_orig advances */
            while (solo_known_all(solo_done + 1)) {
                u64 most = 0;
                for (int i = 0; i < SO.n; i++) {
                    u64 n = ld64(pc + 776 + 72ull * (u64)SO.slot[i]);
                    if (i == 0 || n < most) most = n;
                }
                if (most >= 3) break;
                u32 k = solo_done + 1;
                for (int i = 0; i < SO.n; i++) {
                    u64 q = pc + 768 + 72ull * (u64)SO.slot[i], cap = ld64(q), n = ld64(q + 8);
                    if (!cap || n >= cap) continue;
                    u64 last = n ? (ld64(q + 16) + n) % cap : ld64(q + 16);
                    st64(ld64(q + 32) + 8 * last, rbn_get(i, k, NULL).buttons);
                    st64(q + 24, last); st64(q + 8, n + 1);
                }
                solo_done = k;
                if (solo_done > SO.hle_ref_key) { AcquireSRWLockExclusive(&solo_hle_lock); SO.hle_ref_key = solo_done; ReleaseSRWLockExclusive(&solo_hle_lock); }
                st16(self + 2, (u16)(SO.base + solo_done + 1));
            }
        }
        return 1;
    }
    u8 check = ld8(self + 56);
    u16 late = ld16(self + 0x40000 + 40624);
    if (solo_live && solo_loaded) { solo_loaded = 0; SO.last_load_ms = now_ms(); solo_refill(self); }
    st8(self + 56, 0);   /* (the frame's check is not known yet: solo_checks) */
    u16 want = (u16)(SO.base + solo_done + 2);
    for (int k = 0; k < 4; k++) {
        solo_trim(pc);
        u16 at = ld16(self + 2);
        int ahead = (i16)(at - want) >= 0;
        if (k && ahead) break;
        u64 was[8]; u8 have = ld8(pc + 14);
        if (ahead && solo_live) for (int p = 0; p < 8; p++) { was[p] = ld64(pc + 776 + 72ull * (u64)p); st64(pc + 776 + 72ull * (u64)p, 3); }   /* (full: nothing more) */
        c->x[0] = self;
        orig(c);
        if (ahead && solo_live) for (int p = 0; p < 8; p++) st64(pc + 776 + 72ull * (u64)p, was[p]);
        u8 lost = have & (u8)~ld8(pc + 14);
        if (lost && solo_live)
            for (int i = 0; i < SO.n; i++)
                if (lost >> SO.slot[i] & 1 && i != solo_own && !rbn_gone_after(i)) {
                    u32 last = solo_key_of(at) - 1;
                    fprintf(stderr, "[rb] solo: player %d left the match after frame %u (this game at %u)\n", SO.slot[i] + 1, last, solo_done);
                    rbn_gone(i, last, solo_done);
                }
        if (ld16(self + 2) == at) break;
    }
    solo_trim(pc);
    if (solo_live && !SO.apart && ld8(self + 0x5F) & 1) solo_apart(self);
    if (solo_step_object() == self) { st8(self + 56, check); st16(self + 0x40000 + 40624, late); }
    if (SO.tail && !solo_live && (i16)(ld16(self + 2) - (u16)(SO.base + solo_done)) > 0) {
        SO.tail = 0;
        fprintf(stderr, "[rb] solo: the lockstep is where this game is (%u): its own from here on\n", ld16(self + 2));
    }
    if (solo_live && rb_fast <= 0) solo_take(self, 0);   /* (not while frames run again: a real pad would count against the guess it replaces) */
    return 1;
}
static void solo_waited(void) {
    double t = now_ms();
    SO.waits++; SO.waits_s++;
    solo_auto_reset(t + 5000.0);   /* (a stop of the line, and what it takes to get over it, says nothing about the delay) */
    if (!SO.waiting) {
        SO.waiting = 1; SO.stood_t0 = t;
        /* Debounce per-frame wait flicker during a single stutter episode (500 ms), enforce a 10 s cooldown
         * between auto-bumps so one brief spike cannot ratchet 2f -> 7f in 7 seconds, and respect fixed delay. */
        if (!net_own_fixed && (SO.last_wait_ep_ms == 0 || t - SO.last_wait_ep_ms >= 500.0)) {
            SO.last_wait_ep_ms = t;
            SO.wait_ms[SO.wait_n++ & 7] = t;
            if (SO.wait_n >= 4 && t - SO.wait_ms[(SO.wait_n - 4) & 7] < 10000.0 &&
                (SO.last_bump_ms == 0 || t - SO.last_bump_ms >= 10000.0) && SO.e < SO.e_game) {
                SO.e++; if (SO.e_want < SO.e) SO.e_want = SO.e;
                SO.wait_n = 0; SO.last_bump_ms = t;
                SO.drops = 0; SO.gain = 0; SO.turn = 0;
                net_own_delay = SO.e; InterlockedIncrement(&rb_ping_gen);
                fprintf(stderr, "[rb] solo: the other player's pads came too late 4 times in 10 s: this game's input delay %d from now on\n", SO.e);
            }
        }
    }
}
/* main+0x17547f0, the pad handler: x0 1 with the next frame's pads, or 0, no frame now. A wrong guess is rolled back from
 * here: the frames since run again, and then this one, in this same pass */
int rb_solo_handler(Cpu *c) {
    if (!solo_live) return 0;
    u64 pc = c->x[0];
    u8 state = ld8(SO.self + 98);
    if (solo_step_object() != SO.self || !state || state == 6) { solo_end("the lockstep ended it"); return 0; }
    if (rb_fast <= 0) {
        if (SO.hle) solo_hle_drain(0);
        int go = !SO.hold_end && !SO.hold_io && solo_known_own(solo_done + 1) && rbn_can_run(solo_done + 1);
        u32 bad = rbn_peek_mismatch();
        if (bad && bad <= solo_done && we_sp_ok && kernel_current_thread_id() == S.thread && c->thread == rb_main_kthread) {
            rbn_take_mismatch();
            SO.rolled_same = 1;
            rb_load_anyframe = 1;
            /* Roll back to solo_done (NOT solo_done + 1): catch-up finishes at safe_point(solo_done) with
             * rb_fast == 0, then the new frame solo_done + 1 runs normally with rb_fast == 0 so it ALWAYS
             * hits vi_double_wait() / display_wait_tick() and presents on screen (fixing runaway speedup
             * and back-to-back wiped frames under frequent rollbacks). */
            if (net_rollback(c, 0, solo_done, bad)) {
                dragoon_tail_call(c, c->pc);
                return 1;
            }
            rb_load_anyframe = 0;
            SO.rolled_same = 0;
            SO.refused++;
            if (SO.refused <= 10) fprintf(stderr, "[rb] solo: rollback refused/failed for bad=%u at solo_done=%u (go=%d, mismatch now=%u)\n", bad, solo_done, go, rbn_peek_mismatch());
        }
        if (!go) {
            if (!SO.hold_end && !SO.hold_io) solo_waited();
            c->x[0] = 0;
            return 1;
        }
        if (SO.waiting) { double t = now_ms(); SO.stood_ms += t - SO.stood_t0; SO.wait_end_ms = t; }
        SO.waiting = 0;
        u32 low = net_remote_low();
        int deep = (int)(solo_done + 1 - low);
        SO.o_sum -= deep; SO.o_n++;
        SO.late_sum += deep; SO.late_n++;
        if (deep > SO.deep_s) SO.deep_s = deep;
    }
    u32 key = solo_done + 1;
    u32 k = key & (SO_KEEP - 1);
    if (state == 4) {   /* (state 5 winds the match down with the simulation frozen: don't record or compare it) */
        SO.rng[k] = solo_rng_now(); SO.rng_key[k] = key;
        if (SO.put_key[k] == key && SO.put[k] != SO.rng[k] && ++SO.put_bad <= 5)
            fprintf(stderr, "[rb] solo: the check of frame %u was given out too early (%08x, now %08x): at frame %u, with the others' pads up to %u; now they are up to %u, %d frames still run again\n",
                    key, SO.put[k], SO.rng[k], SO.put_at[k], SO.put_low[k], net_remote_low(), rb_fast);
    }
    for (int s = 0; s < 8; s++) st64(pc + 696 + 8ull * (u64)s, SO.idx[s] < 0 ? 0 : rbn_get(SO.idx[s], key, NULL).buttons);
    solo_done = key; SO.frames++;
    if (SO.hle && solo_done > SO.hle_ref_key) { AcquireSRWLockExclusive(&solo_hle_lock); SO.hle_ref_key = solo_done; ReleaseSRWLockExclusive(&solo_hle_lock); }
    c->x[0] = 1;
    return 1;
}
/* main+0x1755160(pads, out, slot), the step's read of an own player's pad: one read before stays that frame's, also after
 * the fight, as the other games have it */
int rb_solo_pad(Cpu *c) {
    if (SO.hle_reading_pad) return 0;   /* (host lockstep HLE reading the live pad via f_7101755160_orig) */
    if (!solo_live && !(SO.sent && solo_step_object() == SO.self)) return 0;
    u32 slot = (u32)c->x[2], key = solo_key_of(ld16(SO.self + 4));
    int i = slot < 8 ? SO.idx[slot] : -1;
    if (!solo_live && (i32)(key - rbn_local_newest()) > 0) { SO.sent = 0; return 0; }
    if (i < 0 || !solo_known(i, key)) return 0;
    st64(c->x[1], rbn_get(i, key, NULL).buttons);
    c->x[0] = 1;
    return 1;
}
/* around main+0x16d7730, the step: how far ahead it may read, and nothing sent from a frame that runs again.
 * Never carry host-side copies of [self + 136] / [self + 144] across a rollback load: kernel_rb_load() rewinds
 * the fixed guest clock (rb_vtick) back to the save, so writing a post-stall timestamp back into guest memory
 * put the last-send time seconds in the future of the guest clock and silenced all outgoing packets until the
 * clock caught up (trapping both games in a self-perpetuating 18-frame burst / 1-2 s freeze death loop). */
static u8 solo_delay_was;
static i64 solo_saved136, solo_saved144;
int rb_solo_step_before(u64 self) {
    if (!solo_live || self != SO.self) return 0;
    int ahead = (i16)((u16)(SO.base + solo_done + (u32)SO.e) - ld16(self + 2));
    solo_delay_was = ld8(self + 65);
    st8(self + 65, (u8)(ahead < 0 ? 0 : ahead > 60 ? 60 : ahead));
    solo_saved136 = (i64)ld64(self + 136);
    solo_saved144 = (i64)ld64(self + 144);
    if (rb_fast > 1) {
        st64(self + 136, (u64)(solo_saved136 + SO_FAR));
        st64(self + 144, (u64)(solo_saved144 + SO_FAR));
    } else if (solo_saved136 > 2000000) {
        st64(self + 136, (u64)(solo_saved136 - 2000000));   /* (2 ms: a frame a little short is a frame) */
    }
    return 1;
}
/* a frame run again takes one own pad a step, as the first time, but the first time there may have been more steps than
 * frames: the ones sent then are taken up at once */
int rb_solo_step_again(u64 self) {
    if (!solo_live || self != SO.self) return 0;
    u16 next = ld16(self + 4);
    return (i32)(solo_key_of(next) - rbn_local_newest()) <= 0 && (i16)(next - (u16)(SO.base + solo_done + (u32)SO.e)) <= 0;
}
static void solo_checks(u64 self);
void rb_solo_step_after(u64 self) {
    if (!solo_live || self != SO.self) return;
    st8(self + 65, solo_delay_was);
    if (rb_fast > 1) {
        st64(self + 136, (u64)solo_saved136);
        st64(self + 144, (u64)solo_saved144);
    } else if (solo_saved136 > 2000000 && (i64)ld64(self + 136) == solo_saved136 - 2000000) {
        st64(self + 136, (u64)solo_saved136);
    }
    solo_take(self, 1);
    u32 newest = rbn_local_newest();
    double t = now_ms();
    u32 from = SO.sent_new + 1;
    if (newest > from + 60) from = newest - 60;
    for (u32 k = from; k <= newest; k++) { SO.sent_key[k & (SO_KEEP - 1)] = k; SO.sent_ms[k & (SO_KEEP - 1)] = t; }
    SO.sent_new = newest;
    if (rb_fast <= 0) solo_checks(self);
}
/* a connection's packet numbers (main+0x15e200, on the network's own threads): never one given before a load again. The
 * number in memory can stay far behind for a whole fight: a state saved while frames run again holds the number loaded, and
 * the next load may take that state. After the fight each is put right once more, and then left to the game */
void rb_solo_packet(Cpu *c, GuestFn *orig) {
    u64 at = c->x[0];
    if (!solo_packets) { dragoon_wrapped_last(c, 0x710015e200ull, orig); return; }
    AcquireSRWLockExclusive(&solo_pk_lock);
    int k = 0, live = solo_live;
    while (k < 63 && solo_pk[k].at && solo_pk[k].at != at) k++;
    if (solo_pk[k].at != at) {
        if (!live) { ReleaseSRWLockExclusive(&solo_pk_lock); dragoon_wrapped_last(c, 0x710015e200ull, orig); return; }
        solo_pk[k].at = at; solo_pk[k].id = ld16(at + 8); solo_pk[k].over = 0;
    }
    u16 was = solo_pk[k].id;
    if (!solo_pk[k].over && (i16)(was - ld16(at + 8)) > 0) { st16(at + 8, was); InterlockedIncrement64(&solo_packets_on); }
    orig(c);
    solo_pk[k].id = ld16(at + 8);
    if (!live) solo_pk[k].over = 1;
    ReleaseSRWLockExclusive(&solo_pk_lock);
}

/* ---- do the games agree? The frames before which every pad is real ---- */
static void solo_checks(u64 self) {
    if (rbn_peek_mismatch() || SO.waiting || ld8(self + 98) != 4) return;
    static u32 turns;
    if (++turns % 6) return;
    u32 low = net_remote_low() + 1, last = low < solo_done ? low : solo_done;
    int agreed = SO.cmp_ok >= 20 || SO.cmp_bad;   /* (this game's own checks go out once the others' were seen to be made alike) */
    for (int i = 0; i < SO.n; i++) {
        int s = SO.station[i];
        if (SO.nth[i]) continue;
        u64 ring = self + SO_STATION * (u64)s + 38768, size = ld64(ring), n = ld64(ring + 8), first = ld64(ring + 16), data = ld64(ring + 32);
        if (!size || size > 1024 || n > size || !data) continue;
        for (u64 k = 0; k < n; k++) {
            u64 at = data + SO_ENTRY * ((first + n - 1 - k) % size);
            u32 key = solo_key_of(ld16(at));
            if (key > last) continue;
            u32 slot = key & (SO_KEEP - 1);
            if (key < 3 || SO.rng_key[slot] != key) break;
            u8 e[SO_ENTRY]; memcpy(e, P(u8, at), SO_ENTRY);
            size_t o = solo_entry_check(e);
            u32 theirs; memcpy(&theirs, e + o, 4);
            if (s == SO.own_station) {
                if (!theirs && agreed) {
                    u32 w[2] = {SO.rng[slot], 1u << s}; memcpy(G2W(at + o, 8), w, 8);
                    if (SO.put_key[slot] != key) {
                        SO.put_key[slot] = key; SO.put[slot] = SO.rng[slot]; SO.put_low[slot] = low - 1; SO.put_at[slot] = solo_done;
                        u32 wi = SO.wr_n++ & 63; SO.wr[wi].key = key; SO.wr[wi].val = SO.rng[slot]; SO.wr[wi].at_done = solo_done;
                        SO.wr[wi].low = low - 1; SO.wr[wi].bad = rbn_peek_mismatch(); SO.wr[wi].fast = rb_fast; SO.wr[wi].refused = SO.refused;
                    }
                }
            } else if (theirs && SO.cmp_key[slot] != key + 0x1000000u * (u32)i) {
                SO.cmp_key[slot] = key + 0x1000000u * (u32)i;
                if (theirs == SO.rng[slot]) SO.cmp_ok++;
                else {
                    if (!SO.cmp_bad++) SO.cmp_first_bad = key;
                    if (SO.cmp_bad <= 5) fprintf(stderr, "[rb] solo: DESYNC: at frame %u player %d's game had other random generators (%08x) than this one (%08x); this game at %u\n",
                                                 key, SO.slot[i] + 1, theirs, SO.rng[slot], solo_done);
                }
            }
        }
    }
}

/* ---- the pace ----
 * This game's place against the others: how early its pads are there, in frames (SO.early). Less than SO_SPARE and what the
 * jitter asks for: a little faster. More, while the others' pads come too late here: a little slower, so that less is
 * guessed. After a change only pads sent since count (SO.mark). */
static double solo_trip_raw(int station) {
    u32 w = ld32(SO.self + SO_STATION * (u64)station + 38748); float ms; memcpy(&ms, &w, 4);
    return ms > 0 && ms < 5000 ? ms : -1;
}
static double solo_trip(int station) {
    if (station >= 0 && station < 16 && SO.trip_est[station] > 0) return SO.trip_est[station];
    return SO.hle ? -1 : solo_trip_raw(station);
}
/* (solo_frame, once a refresh) Track the lockstep's RTT on the host side so rollback rewinds or stalls collapsing +38748
 * toward 0 do not break solo_sync's early estimate or turn the ping overlay into 0 ms. In host HLE mode, 0x82 ping
 * echoes update SO.trip_est[] directly with real sub-ms RTT. */
static void solo_trip_update(void) {
    if (SO.hle) return;
    double t = now_ms();
    int no_wait = !SO.waiting && (SO.wait_end_ms == 0 || t - SO.wait_end_ms > 1000.0);
    int clean = no_wait && (SO.last_load_ms == 0 || t - SO.last_load_ms > 1000.0);
    for (int i = 0; i < SO.n; i++) {
        int s = SO.station[i];
        if (SO.nth[i] || s == SO.own_station || s < 0 || s >= 16 || rbn_gone_after(i)) continue;
        double raw = solo_trip_raw(s);
        if (raw <= 0) continue;
        double est = SO.trip_est[s];
        if (est <= 0) { SO.trip_est[s] = raw; continue; }
        if (!no_wait) continue;
        if (raw >= est) { SO.trip_est[s] = est + (raw - est) * (clean ? 0.05 : 0.02); continue; }
        if (!clean) continue;   /* (a drop right after a rollback is almost always a rewound lockstep timestamp) */
        SO.trip_est[s] = est + (raw - est) * (raw < est * 0.6 ? 0.01 : 0.05);
    }
}
static void solo_look(u32 key) {
    double over = 1e9, raw = 1e9;
    for (int s = 0; s < 16; s++) {
        double trip = SO.q_n[s] ? solo_trip(s) : -1;
        if (trip < 0) continue;
        double early = (SO.q_min[s] - trip) / SO_FRAME, jitter = (SO.q_sum[s] / SO.q_n[s] - SO.q_min[s]) / SO_FRAME;
        double o = early - SO_SPARE - (jitter > 3 ? 3 : jitter);
        if (o < over) { over = o; SO.early = early; SO.jitter = jitter; }
        if (early - SO_SPARE < raw) raw = early - SO_SPARE;   /* (a stall inflates mean(q)-min(q): never speed up for it) */
    }
    if (over > 1e8 || !SO.o_n) return;
    SO.here = SO.o_sum / SO.o_n;
    int left = SO.e - SO.e_want;
    if (left > 0) {   /* (the own delay goes down: by what the pads are early anyway, the rest made good) */
        int spare = over > 0 ? (int)(over + 0.3) : 0;
        SO.drops = spare < left ? spare : left;
        SO.turn = left - SO.drops + (over - SO.drops < 0 ? SO.drops - over : 0); SO.fast = 1;
        if (SO.drops == left && SO.turn < 0.5) SO.turn = 0;
    } else if (raw < -0.5) { SO.turn = raw < -4 ? 4 : -raw; SO.fast = raw < -2; }
    else if (over > 0.8 && SO.here < 1) {
        double back = over - 0.3 < 1.2 - SO.here ? over - 0.3 : 1.2 - SO.here;
        SO.turn = back > 8 ? -8 : -back;
    }
    if (left <= 0 && !SO.lead_said) {
        SO.lead_said = 1;
        fprintf(stderr, "[rb] solo: frame %u: this game's input delay is %d now (the game's own: %d); its pads are %.1f frames early there, the others' %.1f here\n",
                key, SO.e, SO.e_game, SO.early, SO.here);
    }
}
/* Textbook GGPO-style continuous time sync (behind SSBU_RB_SOLO_SYNC=1, or toggled by SSBU_RB_SOLO_AB):
 * unused pads of ours at the other game = newest sent - newest used - round trip in frames. */
static double solo_ts_e[64], solo_ts_h[64]; static u32 solo_ts_n;
static u32 solo_remote_used(int station) {
    if (SO.hle && station >= 0 && station < 16) {
        AcquireSRWLockExclusive(&solo_hle_lock);
        u32 u = SO.remote_used[station];
        ReleaseSRWLockExclusive(&solo_hle_lock);
        return u;
    }
    return solo_key_of(ld16(SO.self + SO_STATION * (u64)station + 38728)) - 1;
}
static double solo_sync_early(u32 *out_used, double *out_trip) {
    double least = 1e9, t_out = -1; u32 u_out = 0;
    for (int i = 0; i < SO.n; i++) {
        int s = SO.station[i];
        if (SO.nth[i] || s == SO.own_station || rbn_gone_after(i)) continue;
        double trip = solo_trip(s); if (trip < 0) continue;
        u32 used = solo_remote_used(s);
        double q = (double)(i32)(rbn_local_newest() - used) - trip / SO_FRAME;
        if (q < least) { least = q; u_out = used; t_out = trip; }
    }
    if (out_used) *out_used = u_out;
    if (out_trip) *out_trip = t_out;
    return least;
}
static int solo_sync_wanted(void) {
    static int on = -1;
    if (on < 0) { const char *e = getenv("SSBU_RB_SOLO_SYNC"); on = !(e && *e == '0'); }
    return SO.ab_sec > 0 ? SO.ab_mode : on;
}
static void solo_sync(u32 key) {
    u32 used = 0;
    double least = solo_sync_early(&used, NULL);
    if (least > 1e8) return;
    if (SO.waiting) {
        solo_ts_n = 0; SO.sync_last_used = used; SO.sync_stale = 0; return;
    }
    if (used == SO.sync_last_used) {
        if (++SO.sync_stale >= 10) { solo_ts_n = 0; return; }   /* (peer stalled: don't throttle on a frozen `used`) */
    } else {
        SO.sync_last_used = used; SO.sync_stale = 0;
    }
    static int env = -1, win; static double gain, target;
    if (env < 0) {
        const char *e = getenv("SSBU_RB_SOLO_TS");
        win = 20; gain = 0.5; target = 1.5;
        if (e && *e) sscanf(e, "%d,%lf,%lf", &win, &gain, &target);
        if (win < 1) win = 1; if (win > 64) win = 64;
        env = 1;
    }
    solo_ts_e[solo_ts_n % 64] = least;
    solo_ts_h[solo_ts_n % 64] = (double)(i32)(net_remote_low() - key);
    solo_ts_n++;
    /* (if we drifted far ahead during a brief stall, don't wait a full 20-frame window before pulling back) */
    int n = solo_ts_n < (u32)win ? (int)solo_ts_n : win;
    if (n < win && !(n >= 6 && SO.sync_stale == 0)) return;
    double lo = 1e9, h = 0;
    for (int k = 1; k <= n; k++) { double v = solo_ts_e[(solo_ts_n - k) % 64]; if (v < lo) lo = v; h += solo_ts_h[(solo_ts_n - k) % 64] / n; }
    double jit_extra = 0;
    if (SO.hle) {
        double max_jit = 0;
        AcquireSRWLockExclusive(&solo_hle_lock);
        for (int i = 0; i < SO.n; i++) {
            int s = SO.station[i];
            if (SO.nth[i] || s == SO.own_station || s < 0 || s >= 16 || rbn_gone_after(i)) continue;
            if (SO.trip_jit[s] > max_jit) max_jit = SO.trip_jit[s];
        }
        ReleaseSRWLockExclusive(&solo_hle_lock);
        if (max_jit > 2.0 * SO_FRAME) {
            jit_extra = (max_jit - 2.0 * SO_FRAME) / (1.5 * SO_FRAME);
            if (jit_extra > 1.5) jit_extra = 1.5;
        }
    }
    double eff_target = target + jit_extra;
    if (n < win && !(lo > eff_target + 2.0 && h < -2.0)) return;
    SO.early = lo; SO.here = h; SO.jitter = jit_extra; SO.turn = lo - eff_target;
    double err = lo - eff_target, ex = 0;
    if (err > 0.4 && h < 1) { ex = err * gain; if (ex > 1.5) ex = 1.5; }   /* (0.4: catches lo == 2.0 when RTT is an exact multiple of a frame) */
    else if (err < -0.5 && least < eff_target + 0.5) { ex = err * gain; if (ex < -0.8) ex = -0.8; }   /* (stop speeding up once live margin has recovered past eff_target + 0.5, instead of running 19 frames on a stale spike) */
    if (ex != 0) { pace_excused = 1; if (display_tick_stretch(ex)) InterlockedIncrement(&rb_vsync_skip); }
}
static long long solo_d11(void) { long long s = 0; for (int d = 11; d < 16; d++) s += catch_d_n[d]; return s; }
static void solo_ab_tick(u32 key) {
    if (SO.ab_sec <= 0 || SO.e > SO.e_want || SO.drops) return;
    static const int order[4] = {0, 1, 1, 0};   /* ABBA */
    u32 len = (u32)SO.ab_sec * 60u;
    if (!SO.ab_t0) {
        SO.ab_t0 = key; SO.ab_mode = order[SO.ab_seg & 3]; SO.ab_rec = 0;
        solo_ts_n = 0; SO.turn = 0; SO.mark = SO.sent_new; solo_window();
        fprintf(stderr, "[rb] solo AB: seg %d start at frame %u mode=%s\n", SO.ab_seg, key, SO.ab_mode ? "sync" : "patched");
        return;
    }
    u32 age = key - SO.ab_t0;
    if (!SO.ab_rec && age >= 120) {   /* (count from +2 s into each segment, right when the segment's stall lands) */
        SO.ab_rec = 1; SO.ab_rb0 = net_rollbacks; SO.ab_w0 = SO.waits; SO.ab_co0 = catch_over; SO.ab_d11_0 = solo_d11();
        SO.ab_e_sum = 0; SO.ab_e_min = 1e9; SO.ab_h_sum = 0; SO.ab_n = 0;
    }
    if (SO.ab_rec) {
        double q = solo_sync_early(NULL, NULL);
        if (q < 1e8) { SO.ab_e_sum += q; if (q < SO.ab_e_min) SO.ab_e_min = q; }
        SO.ab_h_sum += (double)(i32)(net_remote_low() - key); SO.ab_n++;
    }
    if (age >= len) {
        if (SO.ab_rec && SO.ab_n)
            fprintf(stderr, "[rb] solo AB: seg %d DONE mode=%s frames=%u..%u rb=%lld waits=%lld catch_over=%lld d11=%lld early=%.2f(min %.1f) here=%.2f\n",
                    SO.ab_seg, SO.ab_mode ? "sync" : "patched", SO.ab_t0 + 120, key, net_rollbacks - SO.ab_rb0, SO.waits - SO.ab_w0,
                    catch_over - SO.ab_co0, solo_d11() - SO.ab_d11_0, SO.ab_e_sum / SO.ab_n, SO.ab_e_min, SO.ab_h_sum / SO.ab_n);
        SO.ab_seg++; SO.ab_t0 = key; SO.ab_mode = order[SO.ab_seg & 3]; SO.ab_rec = 0;
        solo_ts_n = 0; SO.turn = 0; SO.mark = SO.sent_new; solo_window();
        fprintf(stderr, "[rb] solo AB: seg %d start at frame %u mode=%s\n", SO.ab_seg, key, SO.ab_mode ? "sync" : "patched");
    }
}
static void solo_trace_row(u32 key) {
    if (!SO.trace) return;
    u32 used = 0; double trip = -1;
    solo_sync_early(&used, &trip);
    fprintf(SO.trace, "%u %u %u %.2f %u %lld %lld %d\n", key, rbn_local_newest(), used, trip, net_remote_low(), net_rollbacks, SO.waits, SO.e);
    if (key % 60 == 0) fflush(SO.trace);
}
static void solo_pace(u32 key) {
    solo_ab_tick(key);
    solo_trace_row(key);
    if (solo_sync_wanted() && SO.e <= SO.e_want && !SO.drops) { SO.turn = 0; solo_sync(key); return; }
    solo_ts_n = 0;
    double t = now_ms(), ex = 0;
    int n = 1000;
    for (int i = 0; i < SO.n; i++) {
        int s = SO.station[i];
        if (SO.nth[i] || s == SO.own_station || rbn_gone_after(i)) continue;
        u32 used = solo_remote_used(s);
        if ((i32)used >= 2 && used > SO.acked[s]) {
            SO.acked[s] = used;
            if (used > SO.mark && SO.sent_key[used & (SO_KEEP - 1)] == used) {
                double q = t - SO.sent_ms[used & (SO_KEEP - 1)];
                if (q < SO.q_min[s]) SO.q_min[s] = q;
                SO.q_sum[s] += q; SO.q_n[s]++;
            }
        }
        if (SO.q_n[s] < n) n = SO.q_n[s];
    }
    if (SO.drops > 0 || SO.turn != 0) {
        if (SO.drops > 0 && (int)key - SO.dropped_at >= 4) { SO.dropped_at = (int)key; SO.drops--; if (SO.e > SO.e_want) { SO.e--; net_own_delay = SO.e; InterlockedIncrement(&rb_ping_gen); } }   /* (not two in a row: a short press falls in none) */
        if (SO.turn > 0) {
            ex = SO.fast ? 0.8 : 0.28;
            if (SO.e > SO.e_want + SO.drops && (SO.gain += ex / SO_FRAME) >= 1) { SO.gain -= 1; SO.e--; net_own_delay = SO.e; InterlockedIncrement(&rb_ping_gen); }
            SO.turn -= ex / SO_FRAME; if (SO.turn < 0) SO.turn = 0;
            ex = -ex;
        } else if (SO.turn < 0) {
            ex = SO.turn < -3 ? 1.5 : SO.turn < -1.5 ? 0.8 : 0.3;
            SO.turn += ex / SO_FRAME; if (SO.turn > 0) SO.turn = 0;
        }
        if (SO.drops <= 0 && SO.turn == 0) { SO.gain = 0; SO.mark = SO.sent_new; solo_window(); }
    } else if (n < 1000 && n >= (SO.e > SO.e_want ? 15 : 20)) { solo_look(key); if (!SO.drops && SO.turn == 0) solo_window(); }
    if (ex) { pace_excused = 1; if (display_tick_stretch(ex)) InterlockedIncrement(&rb_vsync_skip); }
}
/* (solo_frame) pick up a mid-match Online > Input delay change immediately (or within 1 s if the file was edited directly) */
static void solo_delay_poll(u32 key) {
    const char *ev = getenv("SSBU_RB_OWN_DELAY");
    if (ev && *ev) return;
    int g = online_delay_gen();
    if (g == SO.set_gen && key % 60 != 0) return;
    SO.set_gen = g;
    int set = online_delay_setting();
    if (set == SO.set_last) return;
    int was_e = SO.e, was_want = SO.e_want;
    SO.set_last = set;
    SO.e_want = solo_delay_target(set);
    net_own_fixed = set >= 0;
    SO.lead_said = 0; SO.wait_n = 0;
    SO.last_wait_ep_ms = SO.last_bump_ms = 0; solo_auto_reset(0);
    SO.gain = 0; SO.drops = 0; SO.turn = 0;
    if (SO.e < SO.e_want) SO.e = SO.e_want;
    net_own_delay = SO.e;
    SO.mark = SO.sent_new; solo_window();
    InterlockedIncrement(&rb_ping_gen);
    fprintf(stderr, "[rb] solo: frame %u: input delay setting changed to %s (target %d, was %d; now %d, was %d, the game's own: %d)\n",
            key, set >= 0 ? "fixed" : "auto", SO.e_want, was_want, SO.e, was_e, SO.e_game);
}
static int solo_auto_cmp(const void *a, const void *b) { double x = *(const double *)a, y = *(const double *)b; return (x > y) - (x < y); }
static double solo_auto_mid(int n) {   /* (the middle one of the last n seconds: a bad second or two don't count) */
    double v[SO_AUTO_N];
    for (int i = 0; i < n; i++) v[i] = SO.late_s[(SO.late_k - 1 - i) % SO_AUTO_N];
    qsort(v, (size_t)n, sizeof v[0], solo_auto_cmp);
    return n & 1 ? v[n / 2] : (v[n / 2 - 1] + v[n / 2]) / 2;
}
/* (solo_frame, once a second, on Auto) the own delay after how late the others' pads come: see THE OWN DELAY above */
static void solo_auto(void) {
    double t = SO.t_line, late = SO.late_n ? SO.late_sum / SO.late_n : 0;
    int n = SO.late_n, was = SO.e;
    SO.late_sum = 0; SO.late_n = 0;
    if (SO.e > SO.e_want || SO.drops) {   /* (the fight's first seconds, on the way down from the game's delay) */
        if (!SO.auto_down_ms) {   /* (by the round trip as it is now: the one before GO! is the game's own, 15 ms off either way) */
            int want = solo_delay_target(-1);
            SO.e_want = want < SO.e ? want : SO.e;
            if (SO.e <= SO.e_want) SO.drops = 0;
        }
        solo_auto_reset(t + 1000.0);
        return;
    }
    if (n < 30 || SO.waiting || t < SO.auto_from_ms) return;
    /* (a stop looks like jitter to solo_sync: for some ten seconds after it this game runs up to 1.5 frames further ahead,
     * and the others' pads come that much later. A longer delay wouldn't be of use for longer than that) */
    if (SO.wait_end_ms > 0 && t - SO.wait_end_ms < 15000.0 && SO.jitter > SO.auto_jit + 0.3) return;
    SO.auto_jit = SO.jitter;
    SO.late_s[SO.late_k++ % SO_AUTO_N] = late;
    double more = SO.e < SO_AUTO_FELT ? SO_AUTO_LATE : 1 + SO_AUTO_LATE;      /* (later than this: a frame more) */
    double less = SO.e <= SO_AUTO_FELT ? -SO_AUTO_EARLY : 1 - SO_AUTO_EARLY;  /* (less late than this: a frame less) */
    if (SO.late_k >= 6 && SO.e < SO.e_game && (SO.late = solo_auto_mid(6)) > more) {
        SO.e_want = ++SO.e;
        /* (taken back soon after it went down: this line needs it, so the next try waits twice as long) */
        if (SO.auto_down_ms > 0 && t - SO.auto_down_ms < 30000.0) SO.auto_calm = SO.auto_calm * 2 < SO_AUTO_N ? SO.auto_calm * 2 : SO_AUTO_N;
        SO.drops = 0; SO.gain = 0; SO.turn = 0; SO.wait_n = 0;
        net_own_delay = SO.e; InterlockedIncrement(&rb_ping_gen);
    } else if (SO.late_k >= SO.auto_calm && SO.e > solo_auto_least() && (SO.late = solo_auto_mid(SO.auto_calm)) < less) {
        SO.e_want = SO.e - 1; SO.auto_down_ms = t;
        SO.lead_said = 0; SO.wait_n = 0;
        SO.mark = SO.sent_new; solo_window();
    } else return;
    fprintf(stderr, "[rb] solo: the others' pads come %.1f frames %s: this game's input delay goes from %d to %d\n", SO.late < 0 ? -SO.late : SO.late, SO.late < 0 ? "early" : "late", was, SO.e_want);
    solo_auto_reset(t + 2000.0);
}
/* (net_step) a frame shown is saved: the pace, a line a second, and an event of another thread that waits for real pads */
static void solo_frame(u32 key) {
    solo_trip_update();
    solo_delay_poll(key);
    solo_pace(key);
    SO.hold_io = io_on && io_want && !io_confirmed(key + 1);
    if (!SO.hold_io) rb_io_gate(key);
    if (++SO.shown % 60 == 0) {
        int behind = SO.hle ? (int)(key - net_remote_low()) : (int)(i16)((u16)(SO.base + key + 1) - ld16(SO.self + 2));
        double max_trip = -1;
        for (int s = 0; s < 16; s++) { double tr = solo_trip(s); SO.trip[s] = tr > 0 ? (int)(tr + 0.5) : -1; if (tr > max_trip) max_trip = tr; }
        fprintf(stderr, "[rb] solo%s, fight frame %lld (%u), the last 60 shown in %.0f ms: the lockstep %d frames behind this game, the newest guess %d ahead of the real pads at most; %lld rollbacks, stood still %lld times "
                "(%lld in the last second); own delay %d, rtt %.0f ms; its pads %.1f frames early there (jit %.1f), theirs %.1f here (turn %.1f); checks alike %lld, different %lld; packet numbers kept %lld times; a save %.2f ms, a load %.2f ms; the others' pads %.1f frames late\n",
                SO.hle ? " HLE" : "", S.frames, key, now_ms() - SO.t_line, behind, SO.deep_s, net_rollbacks, SO.waits, SO.waits_s, SO.e, max_trip, SO.early, SO.jitter, SO.here, SO.turn, SO.cmp_ok, SO.cmp_bad,
                (long long)solo_packets_on, rb_save_count ? rb_save_parts[3] / (double)rb_save_count : 0.0, rb_load_count ? rb_load_parts[5] / (double)rb_load_count : 0.0,
                SO.late_n ? SO.late_sum / SO.late_n : 0.0);
        SO.waits_s = 0; SO.deep_s = 0; SO.t_line = now_ms();
        if (!net_own_fixed) solo_auto(); else solo_auto_reset(0);
        memset(rb_load_parts, 0, sizeof rb_load_parts); rb_load_count = 0;
        memset(rb_save_parts, 0, sizeof rb_save_parts); rb_save_count = 0; rb_save_gpu_pages = rb_save_gpu_overrun = 0; rb_gdef_saves = rb_gdef_inline = rb_gdef_pages = 0; rb_gdef_wait_ms = 0;
    }
}
static int solo_players(void) { return SO.n; }
/* (rb_net_ping_view: the render thread) the trips as the lockstep measures them */
static int solo_ping_view(NetPingView *v) {
    int n = SO.n < NET_PING_PLAYERS ? SO.n : NET_PING_PLAYERS;
    if (solo_own < 0 || solo_own >= n) return 0;
    v->players = n; v->local = solo_own; v->delay = SO.e; v->delay_how = net_own_fixed ? NET_DELAY_FIXED : NET_DELAY_AUTO;
    for (int p = 0; p < NET_PING_PLAYERS; p++) v->ms[p] = p >= n || SO.station[p] == SO.own_station ? -2 : SO.trip[SO.station[p]];
    return n;
}
static int solo_pre(void) { return SO.pre; }
