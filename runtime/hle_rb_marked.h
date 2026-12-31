/* The savestates' memory with Dragoon (part of hle_rb_state.c): every write to guest memory sets the mark of its block
 * (rt_marks.h), so what changed since the last save or load is read from the marks. No guest memory is write-protected, the
 * system isn't asked, and it works by blocks of 256 bytes: in a fight's frame some 30,000 of them are marked and 11,000
 * changed (3 MB), on 3,700 and 1,700 pages.
 *
 * The rest is as described there: the shadow is the newest state, each older one keeps what the next save overwrote in it.
 * Pages that came or went still go by pages (settle_page), in the same record: put back first, then the blocks.
 *
 * THE EARLY PASS. Most of a save is done before it, while the game runs: the copy threads bring the shadow up to date with
 * what is marked by then, and the save itself looks only at what was marked again. What the shadow had goes to the record of
 * the newest state, as in the save, and the newest state is the shadow with that put back. A load does so.
 *
 * What makes this right is when a mark may be taken back. Whoever writes sets the mark first (compiled code: a wait or
 * a call never comes between the two) or after the write (those a save doesn't wait for: the GPU's thread, the sound's). So:
 *  1. The marks are taken back.
 *  2. Each guest thread has waited, or called something native, since (kernel.c rb_passes): what it had marked by 1 is written.
 *  3. Only now the memory is read. Whatever is written later has its mark again, and is looked at again.
 * In a save or a load every guest thread stands still, which is 2. */
#define MK_BLOCKS (1u << (CH_SHIFT - RT_MARK_SHIFT))   /* of a chunk */
#define MK_PER_PAGE (0x1000u >> RT_MARK_SHIFT)
#define MK_PIECE 1024u                                  /* blocks a thread works on at once: 256 KB */
#define MK_PIECES (4096u / MK_PIECE)                    /* of a page of marks */
#define MK_BATCH 64u                                    /* entries a thread takes at once */
#define MK_STEP 4096u                                   /* entries committed at once: 1 MB */
#define MK_SPAN (1u << (32 - RT_MARK_SHIFT))           /* entries of address space: 4 GB a state */
#define MK_NONE 0xFFFFFFFFu
_Static_assert(sizeof ((Chunk *)0)->bnoted == MK_BLOCKS / 8 && sizeof ((Chunk *)0)->taken == MK_BLOCKS / 8, "a bit for each block");

static struct { long long saves, marked, changed, early, early_marked, early_changed, early_late, looks, look_marked, look_same; double save_ms, early_ms, passes_ms, look_ms; } mk_sum;
static struct { u32 marked, changed; } mk_last;

/* ---- which marks to look at ----
 * Most of the guest's memory is never written in a fight (textures, sounds, models), but to look at all marks would take longer
 * than everything else here. So the marks' own memory is write-protected, or not there yet, page by page: each has the marks of
 * 1 MB. The first mark set in one faults, which puts it on the list of those to look at, and it stays there for the fight.
 * Nothing but compiled code and rt_wrote writes to the marks, never the system. */
#define MK_TABLE_PAGES ((u32)(RT_MARKED_SIZE >> RT_MARK_SHIFT >> 12))
static u32 mk_hot[MK_TABLE_PAGES], mk_place[MK_TABLE_PAGES];   /* those pages, and where each is in the list, + 1 (0: it isn't) */
static u8 mk_mat[MK_TABLE_PAGES];                              /* (SSBU_RB_LAZY_SHADOW) 1: that 1 MB half of c->copy is committed & copied */
static volatile LONG mk_nhot, mk_mat_slabs;
static volatile int mk_lazy_active;
static int mk_lazy_want = -1;
static SRWLOCK mk_hot_lock = SRWLOCK_INIT;
static int mk_cool_wanted;
static long long mk_faults, mk_mat_faults;

static Chunk *mk_chunk(u32 at);
static int mk_slab_has_spill(u32 page);
static int mk_lazy_on(void) {
    if (mk_lazy_want < 0) { const char *e = getenv("SSBU_RB_LAZY_SHADOW"); mk_lazy_want = !(e && *e == '0'); }
    return rt_marks && mk_lazy_want;
}
/* (mk_hot_lock held) Commits the 1 MB half of c->copy covering `page` and copies its present guest pages into it. */
static void mk_materialize_slab_locked(u32 page) {
    if (!mk_lazy_on() || page >= MK_TABLE_PAGES || mk_mat[page]) return;
    Chunk *c = mk_chunk(page << 12);
    if (!c) return;
    const u32 half = (page & 1u) << 20;
    if (!VirtualAlloc(c->copy + half, 1u << 20, MEM_COMMIT, PAGE_READWRITE))
        rt_fatal("rollback: cannot commit 1 MB shadow slab (error %lu)", (unsigned long)GetLastError());
    const u32 k0 = (page & 1u) * 256u, k1 = k0 + 256u;
    for (u32 k = k0; k < k1;) {
        if (!is_present(c, k)) { k++; continue; }
        u32 e = k + 1;
        while (e < k1 && is_present(c, e)) e++;
        memcpy(c->copy + ((size_t)k << 12), c->base + ((size_t)k << 12), (size_t)(e - k) << 12);
        k = e;
    }
    __atomic_store_n(&mk_mat[page], 1, __ATOMIC_RELEASE);
    InterlockedIncrement(&mk_mat_slabs);
}
/* (mk_hot_lock held) Materializes `page` and, if a mark on its last block could spill RT_MARK_BEYOND into `page + 1`,
 * also materializes `page + 1` while its first page is still untouched. */
static void mk_materialize_with_beyond_locked(u32 page) {
    mk_materialize_slab_locked(page);
    if (page + 1 < MK_TABLE_PAGES && !mk_mat[page + 1]) {
        Chunk *cn = mk_chunk((page + 1) << 12);
        if (cn && is_present(cn, ((page + 1) & 1u) * 256u)) mk_materialize_slab_locked(page + 1);
    }
}
static void mk_ensure_slab(u64 guest_addr) {
    if (!mk_lazy_on()) return;
    const u64 at = guest_addr - RT_MARKED;
    if (at >= RT_MARKED_SIZE) return;
    const u32 page = (u32)(at >> (RT_MARK_SHIFT + 12));
    if (__atomic_load_n(&mk_mat[page], __ATOMIC_ACQUIRE)) return;
    AcquireSRWLockExclusive(&mk_hot_lock);
    mk_materialize_slab_locked(page);
    ReleaseSRWLockExclusive(&mk_hot_lock);
}
static void mk_shadow_note_range(u64 at, u64 size) {
    if (!__atomic_load_n(&mk_lazy_active, __ATOMIC_ACQUIRE) || !size) return;
    u64 lo = at & ~0xFFFull, hi = (at + size + 0xFFF) & ~0xFFFull;
    if (hi <= RT_MARKED || lo >= RT_MARKED + RT_MARKED_SIZE) return;
    if (lo < RT_MARKED) lo = RT_MARKED;
    if (hi > RT_MARKED + RT_MARKED_SIZE) hi = RT_MARKED + RT_MARKED_SIZE;
    const u32 p0 = (u32)((lo - RT_MARKED) >> (RT_MARK_SHIFT + 12));
    const u32 p1 = (u32)((hi - 1 - RT_MARKED) >> (RT_MARK_SHIFT + 12));
    for (u32 pg = p0; pg <= p1; pg++) {
        if (!__atomic_load_n(&mk_mat[pg], __ATOMIC_ACQUIRE)) {
            AcquireSRWLockExclusive(&mk_hot_lock);
            mk_materialize_slab_locked(pg);
            ReleaseSRWLockExclusive(&mk_hot_lock);
        }
    }
}
static int mk_slab_is_lazy(u64 guest_addr) {
    if (!__atomic_load_n(&mk_lazy_active, __ATOMIC_ACQUIRE)) return 0;
    const u64 at = guest_addr - RT_MARKED;
    if (at >= RT_MARKED_SIZE) return 0;
    return !__atomic_load_n(&mk_mat[at >> (RT_MARK_SHIFT + 12)], __ATOMIC_ACQUIRE);
}

/* (host.c, on a fault) Whether it was a mark, which can be set now. */
int rb_marks_fault(const void *address) {
    const u64 at = (u64)(uintptr_t)address - (u64)(uintptr_t)rt_marks;
    if (!rt_marks || at >= RT_MARKED_SIZE >> RT_MARK_SHIFT) return 0;
    const u32 page = (u32)(at >> 12);
    int ok = 1;
    AcquireSRWLockExclusive(&mk_hot_lock);
    if (!mk_place[page]) {
        DWORD old;
        u8 *p = rt_marks + ((size_t)page << 12);
        if (mk_lazy_active) {
            int was = mk_mat[page];
            mk_materialize_with_beyond_locked(page);
            if (!was && mk_mat[page]) mk_mat_faults++;
        }
        ok = VirtualAlloc(p, 0x1000, MEM_COMMIT, PAGE_READWRITE) && VirtualProtect(p, 0x1000, PAGE_READWRITE, &old);
        if (ok) {
            mk_hot[mk_nhot] = page;
            __atomic_store_n(&mk_place[page], (u32)mk_nhot + 1, __ATOMIC_SEQ_CST);
            __atomic_store_n(&mk_nhot, mk_nhot + 1, __ATOMIC_RELEASE);
            mk_faults++;
        }
    }
    ReleaseSRWLockExclusive(&mk_hot_lock);
    return ok;
}
static int mk_is_hot(u32 at) { return __atomic_load_n(&mk_place[at >> 12], __ATOMIC_ACQUIRE) != 0; }
static int mk_order(const void *a, const void *b) { u32 x = *(const u32 *)a, y = *(const u32 *)b; return (x > y) - (x < y); }
/* An empty list again (no guest thread runs). all: the marks there are count for nothing. Else only pages without any leave it. */
static void mk_cool(int all) {
    AcquireSRWLockExclusive(&mk_hot_lock);
    const u32 n = (u32)mk_nhot;
    qsort(mk_hot, n, sizeof *mk_hot, mk_order);
    if (all) for (u32 i = 0; i < n; i++) memset(rt_marks + ((size_t)mk_hot[i] << 12), 0, 0x1000);
    DWORD old;
    for (u32 i = 0, e; i < n; i = e) {
        for (e = i + 1; e < n && mk_hot[e] == mk_hot[e - 1] + 1; e++) {}
        VirtualProtect(rt_marks + ((size_t)mk_hot[i] << 12), (size_t)(e - i) << 12, PAGE_READONLY, &old);
    }
    if (all && mk_lazy_on()) __atomic_store_n(&mk_lazy_active, 1, __ATOMIC_RELEASE);
    u32 keep = 0;
    u32 *cooled = NULL, ncooled = 0;
    if (!all && mk_lazy_active && n) cooled = malloc(n * sizeof *cooled);
    for (u32 i = 0; i < n; i++) {
        const u32 page = mk_hot[i];
        const u64 *m = (const u64 *)(rt_marks + ((size_t)page << 12));
        u64 any = 0;
        for (u32 k = 0; k < 512; k++) any |= m[k];   /* (the GPU's thread writes on: set before the protection) */
        if (any && mk_lazy_active) mk_materialize_with_beyond_locked(page);
        if (any && !VirtualProtect((void *)m, 0x1000, PAGE_READWRITE, &old)) rt_fatal("rollback: a page of marks can't be written again");
        mk_place[page] = any ? keep + 1 : 0;
        if (any) mk_hot[keep++] = page;
        else if (cooled && mk_mat[page]) cooled[ncooled++] = page;
    }
    mk_nhot = (LONG)keep;
    /* Reclaim shadow slabs written only during menu/stage loading that are now cold and identical to guest RAM. */
    for (u32 i = 0; i < ncooled; i++) {
        const u32 page = cooled[i];
        if (!mk_mat[page] || mk_place[page] || (page > 0 && mk_place[page - 1])) continue;
        Chunk *c = mk_chunk(page << 12);
        if (!c) continue;
        const u32 w0 = (page & 1u) * (MK_BLOCKS / 128u), w1 = w0 + (MK_BLOCKS / 128u);
        u64 dirty = 0;
        for (u32 w = w0; w < w1; w++) dirty |= c->taken[w];
        if (dirty || mk_slab_has_spill(page)) continue;
        if (VirtualFree(c->copy + ((page & 1u) << 20), 1u << 20, MEM_DECOMMIT)) {
            __atomic_store_n(&mk_mat[page], 0, __ATOMIC_RELEASE);
            InterlockedDecrement(&mk_mat_slabs);
        }
    }
    free(cooled);
    ReleaseSRWLockExclusive(&mk_hot_lock);
}

/* ---- the threads ----
 * They are woken for the early pass, and when the guest's threads are asked to stop; then they wait actively until those go on,
 * so that no work waits for them. Each has its share of the work, about the same one each time, which leaves most of what it
 * reads and writes in its processor's cache, and helps with the others' when that is done. A thread that comes too late isn't
 * waited for. Whoever leads a pass (the thread that saves or loads, or for the early one the first copy thread) goes on when
 * all is done. */
typedef struct Mk {
    u32 self;
    u32 from, end;          /* entries of the record it has taken (mk_note) */
    u32 marked, changed, weight;
} Mk;
static struct { _Alignas(64) volatile LONG next; LONG end; volatile LONG weight; } mk_part[17];
static struct { _Alignas(64) u32 listed; volatile LONG in; } mk_own[17];   /* in: it reads guest memory while the game runs */
static u32 *mk_rows[17], mk_rows_cap;   /* the pieces each has found something in */
static int mk_from_rows;
static volatile u32 mk_parts;
static void (*mk_do)(u32 item, Mk *w);
static Undo *mk_undo;
static _Alignas(64) volatile LONG64 mk_gate;   /* which work it is << 32, whether one can still join, how many have */
#define MK_OPEN 0x10000ll
static _Alignas(64) volatile LONG mk_up;    /* the guest's threads stand still, or are asked to */
static volatile LONG mk_early;              /* an early pass is wanted, or going on */
static volatile LONG mk_leading;            /* it is going on */
static int mk_running;                      /* the pass is an early one: the guest's threads run */
static volatile LONG mk_marked, mk_changed;
static void mk_note_end(Undo *u, u32 from, u32 end);

/* What a save or a load has to do besides, that the next piece of work begins with: one thread each. */
static struct { void (*const *fn)(void *); void *arg; LONG n; volatile LONG next; } mk_beside;
static void mk_with(void (*const *fn)(void *), LONG n, void *arg) { mk_beside.fn = fn; mk_beside.arg = arg; mk_beside.next = 0; mk_beside.n = n; }

/* What the same threads do first, in shares of its own; nothing waits for its end but the end of all. */
static void (*mk_first_do)(u32 item, Mk *w);
static struct { _Alignas(64) volatile LONG next; LONG end; } mk_first_part[17];

static void mk_share(u32 self) {
    Mk w = {self};
    for (LONG i; mk_beside.next < mk_beside.n && (i = InterlockedIncrement(&mk_beside.next) - 1) < mk_beside.n;) mk_beside.fn[i](mk_beside.arg);
    if (mk_first_do)
        for (u32 k = 0; k < mk_parts; k++) {
            const u32 p = (self + k) % mk_parts;
            const LONG end = mk_first_part[p].end;
            for (LONG i; mk_first_part[p].next < end && (i = InterlockedIncrement(&mk_first_part[p].next) - 1) < end;) mk_first_do((u32)i, &w);
        }
    for (u32 k = 0; k < mk_parts; k++) {
        const u32 p = (self + k) % mk_parts;
        const LONG end = mk_part[p].end;
        for (LONG i; mk_part[p].next < end && (i = InterlockedIncrement(&mk_part[p].next) - 1) < end;) mk_do(mk_from_rows ? mk_rows[p][i] : (u32)i, &w);
        if (w.weight) { InterlockedAdd(&mk_part[p].weight, (LONG)w.weight); w.weight = 0; }
    }
    if (mk_undo) mk_note_end(mk_undo, w.from, w.end);
    if (w.marked) InterlockedAdd(&mk_marked, (LONG)w.marked);
    if (w.changed) InterlockedAdd(&mk_changed, (LONG)w.changed);
}
static void mk_open(void (*do_)(u32, Mk *), int from_rows) {
    mk_do = do_;
    mk_from_rows = from_rows;
    if (mk_parts > 1) InterlockedExchange64(&mk_gate, ((mk_gate >> 32) + 1) << 32 | MK_OPEN);
}
static void mk_close(u32 self) {
    mk_share(self);
    if (mk_parts == 1) { _mm_mfence(); return; }
    InterlockedExchangeAdd64(&mk_gate, -MK_OPEN);
    while (mk_gate & (MK_OPEN - 1)) YieldProcessor();
}
static void mk_first(void (*do_)(u32, Mk *), u32 items) {
    for (u32 p = 0; p < mk_parts; p++) { mk_first_part[p].next = (LONG)((u64)items * p / mk_parts); mk_first_part[p].end = (LONG)((u64)items * (p + 1) / mk_parts); }
    mk_first_do = do_;
}
/* do_ for 0..items, in equal shares. */
static void mk_each(void (*do_)(u32, Mk *), u32 items, u32 alone_below) {
    mk_parts = items < alone_below || nworkers < 1 ? 1 : (u32)nworkers + 1;
    for (u32 p = 0; p < mk_parts; p++) { mk_part[p].next = (LONG)((u64)items * p / mk_parts); mk_part[p].end = (LONG)((u64)items * (p + 1) / mk_parts); }
    mk_open(do_, 0);
    mk_close(0);
}

static void mk_wake(int i) { if (i < nworkers) SetEvent(jobs_go[i]); }
static void mk_lead(void);
static void mk_peek(u32 self);
/* (a copy thread, woken) */
static void mk_help(u32 self) {
    const double t = now_ms();
    LONG64 done = -1;
    int peeked = 0;
    mk_wake((int)self * 2 - 1);   /* (each wakes two others: the thread that has it done waits for one only) */
    mk_wake((int)self * 2);
    for (u32 n = 1; mk_up || mk_early; n++) {
        if (self == 1 && mk_early) mk_lead();
        const LONG64 g = mk_gate;
        if ((g & MK_OPEN) && g >> 32 != done && self < mk_parts) {
            if (InterlockedCompareExchange64(&mk_gate, g + 1, g) != g) continue;
            done = g >> 32;
            mk_share(self);
            InterlockedDecrement64(&mk_gate);
        }
        else if (mk_up && !mk_leading && !peeked) { peeked = 1; mk_peek(self); }
        YieldProcessor();
        if (n % 256 == 0) { SwitchToThread(); if (now_ms() - t > 50) return; }   /* (something else holds this up) */
    }
}
/* No early pass goes on after this, and none begins before the guest's threads run again. */
static void mk_early_end(void) {
    mk_early = 0;
    _mm_mfence();
    while (mk_leading) YieldProcessor();
}
static void mk_awake(int up) {
    if (!up) { mk_up = 0; return; }
    if (nworkers < 0) jobs_run();   /* (starts them: no jobs listed) */
    mk_up = 1;
    mk_wake(0);
}
/* (hle_rb_core.c, at the safe point: a save may come, but some guest threads still have jobs to do, which takes a millisecond or
 * so) The time for the early pass. look: (when the game begins to wait for the display) no save comes soon, but maybe a load. So
 * nothing goes to the shadow, which the load would only have to undo: what is marked but as it was loses its mark. */
void rb_early_pass(int look) {
    static int want = -1;
    if (want < 0) { const char *e = getenv("SSBU_RB_EARLY"); want = !(e && *e == '0'); }
    if (!rt_marks || nworkers < 1 || !want || mk_up || !shadow_ok) return;
    if (mk_early || mk_leading) { if (look) return; mk_early_end(); }
    mk_early = look ? 2 : 1;
    mk_wake(0);
}

/* ---- the records ----
 * `bnoted` says which blocks have an entry in the record being filled. It counts for that one only: mk_epoch goes up with each,
 * and a piece's bits are cleared when it is first looked at again. */
static SRWLOCK mk_lock = SRWLOCK_INIT;
/* Room for the record's entries up to `to`. */
static int mk_room(Undo *u, u32 to) {
    if (to <= *(volatile u32 *)&u->bcap) return 1;
    AcquireSRWLockExclusive(&mk_lock);
    int ok = 1;
    if (!u->bdata) u->bdata = VirtualAlloc(NULL, (size_t)MK_SPAN << RT_MARK_SHIFT, MEM_RESERVE, PAGE_READWRITE);
    if (!u->bat) u->bat = VirtualAlloc(NULL, (size_t)MK_SPAN * sizeof *u->bat, MEM_RESERVE, PAGE_READWRITE);
    while (ok && u->bcap < to)
        if (u->bdata && u->bat && u->bcap + MK_STEP <= MK_SPAN &&
            VirtualAlloc(u->bdata + ((size_t)u->bcap << RT_MARK_SHIFT), (size_t)MK_STEP << RT_MARK_SHIFT, MEM_COMMIT, PAGE_READWRITE) &&
            VirtualAlloc(u->bat + u->bcap, MK_STEP * sizeof *u->bat, MEM_COMMIT, PAGE_READWRITE))
            __atomic_store_n(&u->bcap, u->bcap + MK_STEP, __ATOMIC_RELEASE);
        else ok = 0;
    ReleaseSRWLockExclusive(&mk_lock);
    return ok;
}
static void mk_trim(Undo *u, u32 keep) {
    keep = (keep > u->bn ? keep : u->bn) / MK_STEP * MK_STEP + MK_STEP;
    if (u->bcap <= keep) return;
    VirtualFree(u->bdata + ((size_t)keep << RT_MARK_SHIFT), (size_t)(u->bcap - keep) << RT_MARK_SHIFT, MEM_DECOMMIT);
    VirtualFree(u->bat + keep, (size_t)(u->bcap - keep) * sizeof *u->bat, MEM_DECOMMIT);
    u->bcap = keep;
}

typedef struct MkPiece {
    volatile LONG pass;     /* the last pass that has it in a list */
    u32 epoch;              /* the record that its `bnoted` is for */
    volatile u8 spill;      /* the block before it was marked: the first RT_MARK_BEYOND bytes of this one can have been written */
    u8 unused[7];
} MkPiece;
static MkPiece mk_piece[MK_TABLE_PAGES * MK_PIECES];
static int mk_slab_has_spill(u32 page) {
    for (u32 q = 0; q < MK_PIECES; q++) if (mk_piece[page * MK_PIECES + q].spill) return 1;
    return 0;
}
static u32 mk_epoch;
static int mk_new = 1;      /* the record is full (a save) or used up (a load): what comes now is another one's */
static const Undo *mk_noted_in;   /* it, once there is something in it */
static void mk_begin(void) {
    if (!mk_new) return;
    mk_new = 0;
    mk_noted_in = NULL;
    mk_epoch++;
    if (undo_pushed) {
        for (u32 i = 0; i < nchunks; i++) memset(chunk_map[chunk_ids[i]]->pushed, 0, sizeof chunk_map[0]->pushed);
        undo_pushed = 0;
    }
}
/* What block b of the chunk holds in the shadow goes to the record, if that has nothing of it yet. The caller has the block's
 * piece to itself. w: the entries it has taken. 0: there is no room. */
static int mk_note(Undo *u, Chunk *c, u32 b, Mk *w) {
    if (!u) return 1;
    const u32 at = (u32)(((u64)(uintptr_t)c->base - RT_MARKED) >> RT_MARK_SHIFT) + b, page = b / MK_PER_PAGE;
    MkPiece *p = &mk_piece[at / MK_PIECE];
    if (p->epoch != mk_epoch) { memset(c->bnoted + b / MK_PIECE * (MK_PIECE / 64), 0, MK_PIECE / 8); p->epoch = mk_epoch; }
    if (c->bnoted[b >> 6] >> (b & 63) & 1 || c->pushed[page >> 6] >> (page & 63) & 1) return 1;
    if (w->from == w->end) {
        w->end = (u32)InterlockedAdd((volatile LONG *)&u->bn, MK_BATCH);
        w->from = w->end - MK_BATCH;
        if (!mk_room(u, w->end)) { InterlockedAdd((volatile LONG *)&u->bn, -(LONG)MK_BATCH); w->from = w->end = 0; return 0; }
    }
    c->bnoted[b >> 6] |= 1ull << (b & 63);
    u->bat[w->from] = at;
    memcpy(u->bdata + ((size_t)w->from << RT_MARK_SHIFT), c->copy + ((size_t)b << RT_MARK_SHIFT), RT_MARK_BLOCK);
    w->from++;
    return 1;
}
/* Whether the record has block b. */
static int mk_noted(const Chunk *c, u32 at) {
    return mk_piece[at / MK_PIECE].epoch == mk_epoch && c->bnoted[at % MK_BLOCKS / 64] >> (at & 63) & 1;
}
static void mk_note_end(Undo *u, u32 from, u32 end) { for (; from < end; from++) u->bat[from] = MK_NONE; }

/* ---- the marks, taken ----
 * They go to their chunk's `taken`, and stay there until the block has been dealt with, whatever happens in between. The pieces
 * with any, and those with a `spill`, are on the list of the thread that took them. */
static Chunk *mk_chunk(u32 at) { return chunk_map ? chunk_map[(RT_MARKED >> CH_SHIFT) + at / MK_BLOCKS] : NULL; }
static u32 mk_seen;                      /* pages on the hot list, for this pass */
static u32 mk_bound[18], mk_bound_n;     /* where on it each thread's share begins */
static LONG mk_pass;
static u64 mk_bits(const u8 *m) {
    const __m128i zero = _mm_setzero_si128(), *x = (const __m128i *)m;
    const __m128i a = _mm_load_si128(x), b = _mm_load_si128(x + 1), c = _mm_load_si128(x + 2), d = _mm_load_si128(x + 3);
    if (_mm_movemask_epi8(_mm_cmpeq_epi8(_mm_or_si128(_mm_or_si128(a, b), _mm_or_si128(c, d)), zero)) == 0xFFFF) return 0;
    return ~((u64)(u32)_mm_movemask_epi8(_mm_cmpeq_epi8(a, zero)) | (u64)(u32)_mm_movemask_epi8(_mm_cmpeq_epi8(b, zero)) << 16 |
             (u64)(u32)_mm_movemask_epi8(_mm_cmpeq_epi8(c, zero)) << 32 | (u64)(u32)_mm_movemask_epi8(_mm_cmpeq_epi8(d, zero)) << 48);
}
static void mk_list(u32 piece, Mk *w) {
    if (InterlockedExchange(&mk_piece[piece].pass, mk_pass) != mk_pass) mk_rows[w->self][mk_own[w->self].listed++] = piece;
}
static void mk_take_page(u32 i, Mk *w) {
    if (mk_running && !mk_early) return;
    const u32 at = mk_hot[i] << 12;
    Chunk *c = mk_chunk(at);
    if (!c) return;   /* (no memory of the guest's) */
    u8 *m = rt_marks + at;
    u64 *t = c->taken + at % MK_BLOCKS / 64;
    w->weight += 16;
    for (u32 q = 0; q < MK_PIECES; q++) {
        const u32 piece = at / MK_PIECE + q;
        u32 n = 0;
        for (u32 k = q * (MK_PIECE / 64); k < (q + 1) * (MK_PIECE / 64); k++) {
            const u64 bits = mk_bits(m + k * 64);
            for (u64 left = bits; left; left &= left - 1) __atomic_store_n(&m[k * 64 + (u32)__builtin_ctzll(left)], 0, __ATOMIC_RELAXED);
            if (bits) { t[k] |= bits; w->marked += (u32)__builtin_popcountll(bits); }
            if (t[k]) n += (u32)__builtin_popcountll(t[k]);
        }
        if (n || mk_piece[piece].spill) mk_list(piece, w);
        /* (the next piece may be another thread's, or not on the hot list) */
        if (t[(q + 1) * (MK_PIECE / 64) - 1] >> 63 && piece + 1 < MK_TABLE_PAGES * MK_PIECES && mk_chunk((piece + 1) * MK_PIECE)) {
            mk_ensure_slab(RT_MARKED + ((u64)((piece + 1) * MK_PIECE) << RT_MARK_SHIFT));
            mk_piece[piece + 1].spill = 1;
            mk_list(piece + 1, w);
        }
        w->weight += n;
    }
}
/* A block that can't be dealt with now, for the next pass. */
static void mk_keep(Chunk *c, u32 at) {
    if (mk_is_hot(at)) c->taken[at % MK_BLOCKS / 64] |= 1ull << (at & 63);
    else __atomic_store_n(&rt_marks[at], 1, __ATOMIC_SEQ_CST);   /* (which puts it on the hot list) */
}
/* (settle_page) All of page k, which came, or went and came back. */
static void mk_page(Chunk *c, u32 k) {
    const u32 at = (u32)(((u64)(uintptr_t)c->base - RT_MARKED) >> RT_MARK_SHIFT) + k * MK_PER_PAGE;
    for (u32 i = 0; i < MK_PER_PAGE; i++) mk_keep(c, at + i);
}
/* The blocks taken in a piece, and those behind them, of which only the first bytes can have been written: MK_BEHIND. */
#define MK_BEHIND 0x8000u
static u32 mk_blocks(u32 piece, Chunk *c, u16 list[MK_PIECE + 1]) {
    u64 *t = c->taken + piece * MK_PIECE % MK_BLOCKS / 64, before = mk_piece[piece].spill;
    u32 n = 0;
    mk_piece[piece].spill = 0;
    for (u32 k = 0; k < MK_PIECE / 64; k++) {
        const u64 bits = t[k];
        if (bits) t[k] = 0;
        for (u64 left = bits | (bits << 1 | before); left; left &= left - 1) {
            const u32 z = (u32)__builtin_ctzll(left);
            list[n++] = (u16)(k * 64 + z) | (bits >> z & 1 ? 0 : MK_BEHIND);
        }
        before = bits >> 63;
    }
    return n;
}

/* The shares of the hot list by what each of the last ones had to do. */
static void mk_balance(void) {
    const u32 helpers = mk_parts - 1;
    u32 to[18];
    u64 all = 0, sum = 0;
    for (u32 p = 1; p <= helpers; p++) all += (u64)mk_part[p].weight;
    if (helpers < 2 || !all) return;
    for (u32 k = 2, p = 1; k <= helpers; k++) {
        const u64 want = all * (k - 1) / helpers;
        while (p < helpers && sum + (u64)mk_part[p].weight < want) sum += (u64)mk_part[p++].weight;
        to[k] = mk_bound[p] + (u32)((mk_bound[p + 1] - mk_bound[p]) * (want - sum) / (mk_part[p].weight ? (u64)mk_part[p].weight : 1));
    }
    memcpy(mk_bound + 2, to + 2, (helpers - 1) * sizeof *to);
}
/* The hot list in shares. */
static void mk_shares(void) {
    const u32 n = mk_seen = (u32)__atomic_load_n(&mk_nhot, __ATOMIC_ACQUIRE), helpers = nworkers < 1 || n < 4 ? 0 : (u32)nworkers;
    mk_parts = helpers + 1;
    if (n * (MK_PIECES + 1) > mk_rows_cap) {
        mk_rows_cap = n * (MK_PIECES + 1) * 2;
        for (u32 p = 0; p < 17; p++) if (!(mk_rows[p] = realloc(mk_rows[p], mk_rows_cap * sizeof **mk_rows))) rt_fatal("rollback: out of memory (the marks' list)");
    }
    if (n < mk_bound_n || !mk_bound_n) for (u32 p = 1; p <= helpers; p++) mk_bound[p] = (p - 1) * n / helpers;
    mk_bound_n = helpers ? n : 0;
    mk_bound[helpers + 1] = n;
    for (u32 p = 0; p < mk_parts; p++) {
        mk_part[p].next = p ? (LONG)mk_bound[p] : 0;
        mk_part[p].end = p ? (LONG)mk_bound[p + 1] : helpers ? 0 : (LONG)n;
        mk_part[p].weight = 0;
        mk_own[p].listed = 0;
    }
    mk_pass++;
}
static void mk_take(u32 self, int balance) {
    mk_shares();
    mk_open(mk_take_page, 0);
    mk_close(self);
    if (balance) mk_balance();
    for (u32 p = 0; p < mk_parts; p++) { mk_part[p].next = 0; mk_part[p].end = (LONG)mk_own[p].listed; }
}

/* Without a branch for each part: whether a block changed is as good as random. */
static int mk_same(const u8 *a, const u8 *b, u32 n) {
#ifdef __AVX2__
    __m256i d = _mm256_setzero_si256();
    for (u32 i = 0; i < n; i += 32) d = _mm256_or_si256(d, _mm256_xor_si256(_mm256_loadu_si256((const __m256i *)(a + i)), _mm256_loadu_si256((const __m256i *)(b + i))));
    return _mm256_testz_si256(d, d);
#else
    __m128i d = _mm_setzero_si128();
    for (u32 i = 0; i < n; i += 16) d = _mm_or_si128(d, _mm_xor_si128(_mm_loadu_si128((const __m128i *)(a + i)), _mm_loadu_si128((const __m128i *)(b + i))));
    return _mm_movemask_epi8(_mm_cmpeq_epi8(d, _mm_setzero_si128())) == 0xFFFF;
#endif
}

static void mk_fetch(const Chunk *c, u32 b) {
    const u8 *p = c->base + ((size_t)b << RT_MARK_SHIFT), *q = c->copy + ((size_t)b << RT_MARK_SHIFT);
    for (u32 i = 0; i < RT_MARK_BLOCK; i += 64) { _mm_prefetch((const char *)p + i, _MM_HINT_T0); _mm_prefetch((const char *)q + i, _MM_HINT_T0); }
}
/* (while the guest's threads are being stopped) The memory of a thread's share, as far as there are marks already, is asked for.
 * Nothing is read, so it doesn't matter what those threads do. */
static void mk_peek(u32 self) {
    if (self > (u32)nworkers || !mk_bound_n) return;
    for (u32 i = mk_bound[self]; i < mk_bound[self + 1] && i < (u32)mk_nhot && !(mk_gate & MK_OPEN) && mk_up; i++) {
        const u32 at = mk_hot[i] << 12;
        const Chunk *c = mk_chunk(at);
        if (!c) continue;
        for (u32 k = 0; k < 64; k++)
            for (u64 left = mk_bits(rt_marks + at + k * 64); left; left &= left - 1) mk_fetch(c, at % MK_BLOCKS + k * 64 + (u32)__builtin_ctzll(left));
    }
}

/* ---- the game's threads and the early pass ---- */
static volatile LONG mk_wait_outside;
/* A piece in an early pass: 0 if that has been told to stop. The piece stays for the next pass. */
static int mk_enter(u32 piece, Mk *w) {
    volatile LONG *in = &mk_own[w->self].in;
    for (;;) {
        if (!mk_early) break;
        InterlockedExchange(in, 1);
        if (!mk_wait_outside) return 1;
        InterlockedExchange(in, 0);
        while (mk_wait_outside) YieldProcessor();
    }
    if (mk_piece[piece].spill && !mk_is_hot(piece * MK_PIECE)) mk_keep(mk_chunk(piece * MK_PIECE), piece * MK_PIECE);   /* (nobody would look at it) */
    return 0;
}
static void mk_away(u64 at, u64 size, int away) {
    for (u64 a = at & ~0xFFFull; a < at + size;) {
        const u64 end = (a | ((1ull << CH_SHIFT) - 1)) + 1;
        Chunk *c = chunk_of(G2V(a), 0);
        for (; a < end && a < at + size; a += 0x1000) {
            const u32 k = (u32)(a >> 12) & (CH_PAGES - 1);
            if (!c) continue;
            if (away) __atomic_fetch_or(&c->away[k >> 6], 1ull << (k & 63), __ATOMIC_SEQ_CST);
            else c->away[k >> 6] &= ~(1ull << (k & 63));
        }
    }
}
/* (kernel.c, before it takes these pages from the guest, or gives it some) They are out of bounds until the next save or load,
 * which has a look at the whole of them. */
void rb_marks_away(u64 at, u64 size) {
    if (!rt_marks) return;
    InterlockedIncrement(&mk_wait_outside);
    for (u32 p = 0; p < 17; p++) while (mk_own[p].in) YieldProcessor();
    mk_away(at, size, 1);
    InterlockedDecrement(&mk_wait_outside);
}
/* Until each guest thread has waited or called something native since now (kernel.c). 0: told to stop before. */
static int mk_passes(void) {
    static u32 was[1024];
    _mm_mfence();
    const u32 n = (u32)rb_npasses;
    for (u32 i = 0; i < n; i++) was[i] = rb_passes[i].n;
    for (u32 i = 0; i < n; i++)
        for (u32 k = 1; was[i] & 1 && rb_passes[i].n == was[i]; k++) {
            if (!mk_early) return 0;
            YieldProcessor();
            if (k % 64 == 0) SwitchToThread();
        }
    return 1;
}

/* ---- a save: what was written goes to the shadow where it differs, and what that had to the record ---- */
static int mk_save_block(Chunk *c, u32 b, u32 bytes, Mk *w) {
    const u32 page = b / MK_PER_PAGE;
    if (!is_present(c, page)) return !mk_running;   /* (a new page: once the layout has been looked at) */
    if (mk_running && __atomic_load_n(&c->away[page >> 6], __ATOMIC_RELAXED) >> (page & 63) & 1) return 0;
    const u8 *now = c->base + ((size_t)b << RT_MARK_SHIFT);
    u8 *shadow = c->copy + ((size_t)b << RT_MARK_SHIFT);
    if (mk_same(now, shadow, bytes)) return 1;
    if (!mk_note(mk_undo, c, b, w)) { if (mk_running) return 0; undo_lost = 1; }
    memcpy(shadow, now, bytes);
    w->changed++;
    return 1;
}
/* ---- a load: what was written goes back to what the shadow has ---- */
static int mk_later;   /* the GPU's own pages wait until its thread is done (memory_load's "beside") */
static int mk_back_block(Chunk *c, u32 b, u32 bytes, Mk *w) {
    if (!is_present(c, b / MK_PER_PAGE)) return 1;
    u8 *now = c->base + ((size_t)b << RT_MARK_SHIFT);
    const u8 *shadow = c->copy + ((size_t)b << RT_MARK_SHIFT);
    if (mk_later && is_gpu_page(now)) return 0;
    if (mk_same(now, shadow, bytes)) return 1;
    memcpy(now, shadow, bytes);
    w->changed++;
    return 1;
}
#define MK_AHEAD 8u   /* the memory of the next few is asked for while one is worked on: they lie scattered */
static inline __attribute__((always_inline)) void mk_do_piece(u32 piece, Mk *w, int (*block)(Chunk *, u32, u32, Mk *)) {
    u16 list[MK_PIECE + 1];
    const u32 at = piece * MK_PIECE, first = at % MK_BLOCKS;
    Chunk *c = mk_chunk(at);
    if (mk_running && !mk_enter(piece, w)) return;
    const u32 n = mk_blocks(piece, c, list);
    for (u32 i = 0; i < MK_AHEAD && i < n; i++) mk_fetch(c, first + (list[i] & (MK_BEHIND - 1)));
    for (u32 i = 0; i < n; i++) {
        if (i + MK_AHEAD < n) mk_fetch(c, first + (list[i + MK_AHEAD] & (MK_BEHIND - 1)));
        const u32 b = list[i] & (MK_BEHIND - 1);
        if (!block(c, first + b, list[i] & MK_BEHIND ? RT_MARK_BEYOND : RT_MARK_BLOCK, w)) mk_keep(c, at + b);
    }
    if (mk_running) __atomic_store_n(&mk_own[w->self].in, 0, __ATOMIC_RELEASE);
}
/* (a look) 0: it changed, and stays marked. */
static int mk_look_block(Chunk *c, u32 b, u32 bytes, Mk *w) {
    const u32 page = b / MK_PER_PAGE;
    if (!is_present(c, page) || __atomic_load_n(&c->away[page >> 6], __ATOMIC_RELAXED) >> (page & 63) & 1 ||
        !mk_same(c->base + ((size_t)b << RT_MARK_SHIFT), c->copy + ((size_t)b << RT_MARK_SHIFT), bytes)) return 0;
    w->changed++;   /* (which here is: one less) */
    return 1;
}
static void mk_look_piece(u32 piece, Mk *w) { mk_do_piece(piece, w, mk_look_block); }
static void mk_save_piece(u32 piece, Mk *w) { mk_do_piece(piece, w, mk_save_block); }
static void mk_back_piece(u32 piece, Mk *w) { mk_do_piece(piece, w, mk_back_block); }

static int mk_kept;   /* (the last load) the state's record goes on: mk_kept_part */
/* ---- at once ----
 * While the guest's threads stand still, the marks needn't all be taken before the first block is looked at: a page's are, and
 * then its blocks. The first bytes of the next page, which the last block's mark speaks for too, may be another thread's: a load
 * does them all the same (both write what the shadow has), a save leaves them for the end. */
static inline __attribute__((always_inline)) void mk_do_page(u32 i, Mk *w, int load) {
    const u32 at = mk_hot[i] << 12, first = at % MK_BLOCKS;
    Chunk *c = mk_chunk(at);
    if (!c) return;
    u8 *m = rt_marks + at;
    u64 *t = c->taken + first / 64, before = 0;
    u16 list[4096];
    u32 n = 0;
    for (u32 k = 0; k < 64; k++) {
        if (k % (MK_PIECE / 64) == 0) {
            MkPiece *p = &mk_piece[(at + k * 64) / MK_PIECE];
            if (p->spill) { p->spill = 0; before = 1; }
        }
        u64 bits = mk_bits(m + k * 64);
        for (u64 left = bits; left; left &= left - 1) __atomic_store_n(&m[k * 64 + (u32)__builtin_ctzll(left)], 0, __ATOMIC_RELAXED);
        if (t[k]) { bits |= t[k]; t[k] = 0; }
        w->marked += (u32)__builtin_popcountll(bits);
        for (u64 left = bits | (bits << 1 | before); left; left &= left - 1) {
            const u32 z = (u32)__builtin_ctzll(left);
            list[n++] = (u16)(k * 64 + z) | (bits >> z & 1 ? 0 : MK_BEHIND);
        }
        before = bits >> 63;
    }
    w->weight += 16 + n;
    if (!n) return;
    _mm_mfence();   /* (the GPU's thread writes, then marks: what it writes after its mark was taken back has one again) */
    if (before && at + 4096 < MK_TABLE_PAGES * 4096u) {
        Chunk *next = mk_chunk(at + 4096);
        if (next) mk_ensure_slab(RT_MARKED + ((u64)(at + 4096) << RT_MARK_SHIFT));
        if (next && load) { if (!mk_noted(next, at + 4096)) mk_back_block(next, (at + 4096) % MK_BLOCKS, RT_MARK_BEYOND, w); }
        else if (next) { mk_piece[at / MK_PIECE + MK_PIECES].spill = 1; mk_list(at / MK_PIECE + MK_PIECES, w); }
    }
    for (u32 q = 0; q < MK_AHEAD && q < n; q++) mk_fetch(c, first + (list[q] & (MK_BEHIND - 1)));
    for (u32 q = 0; q < n; q++) {
        if (q + MK_AHEAD < n) mk_fetch(c, first + (list[q + MK_AHEAD] & (MK_BEHIND - 1)));
        const u32 b = list[q] & (MK_BEHIND - 1), bytes = list[q] & MK_BEHIND ? RT_MARK_BEYOND : RT_MARK_BLOCK;
        if (load && mk_noted(c, at + b)) { if (mk_kept) mk_keep(c, at + b); continue; }   /* (the record has it: mk_record_part, mk_kept_part) */
        if (!(load ? mk_back_block(c, first + b, bytes, w) : mk_save_block(c, first + b, bytes, w))) mk_keep(c, at + b);
    }
}
static void mk_save_page(u32 i, Mk *w) { mk_do_page(i, w, 0); }
static void mk_back_page(u32 i, Mk *w) { mk_do_page(i, w, 1); }

static Undo *mk_newest(void);   /* (hle_rb_state.c) the newest state's record */
static int mk_gpu_done(void);   /* (hle_rb_state.c) the last save has all that the GPU still wrote for it */
static int mk_early_ran;
/* (the first copy thread) The early pass, or the look. */
static void mk_lead(void) {
    InterlockedExchange(&mk_leading, 1);
    const int look = mk_early == 2;
    while (mk_early && !mk_gpu_done()) { YieldProcessor(); SwitchToThread(); }
    if (mk_early) {
        const double t = now_ms();
        mk_running = 1;
        if (!look) mk_begin();
        mk_marked = mk_changed = 0;
        mk_undo = NULL;
        mk_take(1, 1);
        const double tp = now_ms();
        if (mk_passes()) {
            if (!look) { mk_sum.passes_ms += now_ms() - tp; mk_noted_in = mk_undo = mk_newest(); }
            mk_open(look ? mk_look_piece : mk_save_piece, 1);
            mk_close(1);
            mk_undo = NULL;
            if (look) { mk_sum.looks++; mk_sum.look_ms += now_ms() - t; mk_sum.look_marked += mk_marked; mk_sum.look_same += mk_changed; }
            else { mk_early_ran = 1; mk_sum.early++; mk_sum.early_ms += now_ms() - t; mk_sum.early_changed += mk_changed; }
        }
        else if (!look) mk_sum.early_late++;
        if (!look) mk_sum.early_marked += mk_marked;
        mk_running = 0;
    }
    mk_early = 0;
    __atomic_store_n(&mk_leading, 0, __ATOMIC_SEQ_CST);
}

/* A record's blocks go to the shadow, and to memory at once if no page came or went; else they are marked. From the oldest state
 * wanted to the newest: of a block that several have, the oldest counts (its bit in `bnoted`, which no save needs any more). */
static const Undo *mk_record;
static int mk_several, mk_direct;
/* The record stays as it is: its state is the newest from now on, and the shadow ahead of it, as after an early pass. So only
 * memory is written, and marked, as it isn't what the shadow has. (The frames run again mostly write what is there already.) */
static void mk_kept_part(u32 item, Mk *w) {
    (void)w;
    const Undo *u = mk_record;
    const u32 e = (item + 1) * MK_BATCH < u->bn ? (item + 1) * MK_BATCH : u->bn;
    for (u32 i = item * MK_BATCH; i < e; i++) {
        const u32 at = u->bat[i], next = i + MK_AHEAD < u->bn ? u->bat[i + MK_AHEAD] : MK_NONE;
        if (next != MK_NONE) {
            const Chunk *c = mk_chunk(next);
            const u8 *p = c->base + ((size_t)(next % MK_BLOCKS) << RT_MARK_SHIFT);
            for (u32 k = 0; k < RT_MARK_BLOCK; k += 64) _mm_prefetch((const char *)p + k, _MM_HINT_T0);
        }
        if (at == MK_NONE) continue;
        const Chunk *c = mk_chunk(at);
        const u32 b = at % MK_BLOCKS;
        if (!is_present(c, b / MK_PER_PAGE)) continue;
        memcpy(c->base + ((size_t)b << RT_MARK_SHIFT), u->bdata + ((size_t)i << RT_MARK_SHIFT), RT_MARK_BLOCK);
        __atomic_store_n(&rt_marks[at], 1, __ATOMIC_RELEASE);
    }
}
static void mk_record_part(u32 item, Mk *w) {
    (void)w;
    const Undo *u = mk_record;
    const u32 e = (item + 1) * MK_BATCH < u->bn ? (item + 1) * MK_BATCH : u->bn;
    for (u32 i = item * MK_BATCH; i < e; i++) {
        const u32 at = u->bat[i], next = i + MK_AHEAD < u->bn ? u->bat[i + MK_AHEAD] : MK_NONE;
        if (next != MK_NONE) mk_fetch(mk_chunk(next), next % MK_BLOCKS);
        if (at == MK_NONE) continue;
        Chunk *c = mk_chunk(at);
        const u32 b = at % MK_BLOCKS;
        const u64 bit = 1ull << (b & 63);
        const u8 *was = u->bdata + ((size_t)i << RT_MARK_SHIFT);
        u8 *now = c->base + ((size_t)b << RT_MARK_SHIFT);
        if (mk_several && __atomic_fetch_or(&c->bnoted[b >> 6], bit, __ATOMIC_RELAXED) & bit) continue;
        mk_ensure_slab(RT_MARKED + ((u64)at << RT_MARK_SHIFT));
        memcpy(c->copy + ((size_t)b << RT_MARK_SHIFT), was, RT_MARK_BLOCK);
        if (mk_direct && is_present(c, b / MK_PER_PAGE) && !(mk_later && is_gpu_page(now))) memcpy(now, was, RT_MARK_BLOCK);
        else __atomic_store_n(&rt_marks[at], 1, __ATOMIC_RELEASE);
    }
}
static void mk_none_noted(u32 i, Mk *w) { (void)w; memset(chunk_map[chunk_ids[i]]->bnoted, 0, MK_BLOCKS / 8); }
static void mk_records(int oldest, int newest) {
    int used = 0;
    for (int a = newest; a <= oldest; a++) used += slot_undo(a)->bn != 0;
    mk_several = used > 1;
    if (mk_several) mk_each(mk_none_noted, nchunks, 64);
    mk_new = 1;
    for (int a = oldest; a >= newest; a--) {
        mk_record = slot_undo(a);
        if (mk_record->bn) mk_each(mk_record_part, (mk_record->bn + MK_BATCH - 1) / MK_BATCH, 8);
    }
}
static void mk_back(void (*const *host)(void *), LONG nhost, void *arg) {
    mk_take(0, 0);
    mk_with(host, nhost, arg);
    mk_open(mk_back_piece, 1);
    mk_close(0);
    mk_beside.n = 0;
}

/* The pages that came or went since the last save or load (as sync has it). */
static void mk_layout(int to_shadow) {
    static u64 guest[16384][2];
    u32 ng;
    const LONG n = rb_mem_nchanged;
    mstat.whole = 0; mstat.whole_pages = 0;
    if (!n && !kernel_rb_map_changed) return;
    kernel_rb_map_changed = 0;
    const u64 sig = kmap(guest, &ng);
    if (n > RB_CHANGES) for (u32 i = 0; i < nchunks; i++) memset(chunk_map[chunk_ids[i]]->away, 0, sizeof chunk_map[0]->away);
    if ((n > RB_CHANGES && (rb_mem_wide || !ovf_on())) || (sig != kmap_sig && !n)) {
        for (u32 i = 0; i < nchunks; i++) memset(chunk_map[chunk_ids[i]]->away, 0, sizeof chunk_map[0]->away);
        settle_all(to_shadow);
        mstat.whole = 1;
    }
    else {
        if (n > RB_CHANGES) settle_overflow(to_shadow);
        for (LONG i = 0; i < n && i < RB_CHANGES; i++) mk_away(rb_mem_changed[i][0], rb_mem_changed[i][1], 0);
        for (LONG i = 0; i < n && i < RB_CHANGES; i++)
            settle_range((u8 *)(uintptr_t)(rb_mem_changed[i][0] & ~0xFFFull), (u8 *)(uintptr_t)((rb_mem_changed[i][0] + rb_mem_changed[i][1] + 0xFFF) & ~0xFFFull), to_shadow);
        if (to_shadow) kmap_sig = sig;
    }
    mem_changes_clear();
}

/* host: what else a state holds. */
static void mk_save(int again, void (*const *host)(void *), LONG nhost, void *arg) {
    double t = now_ms();
    if (!again) {
        mk_begin();
        gpu_set_refresh(1);
        mk_layout(1);
        mstat.t[4] = now_ms() - t;
        mk_marked = mk_changed = 0;
    }
    mk_noted_in = mk_undo = undo_to;
    mk_shares();
    mk_with(host, nhost, arg);
    mk_open(mk_save_page, 0);
    mk_close(0);
    mk_beside.n = 0;
    if (!mk_early_ran) mk_balance();
    mk_early_ran = 0;
    Mk w = {0};
    for (u32 p = 0; p < mk_parts; p++) for (u32 i = 0; i < mk_own[p].listed; i++) mk_save_piece(mk_rows[p][i], &w);
    if (mk_undo) mk_note_end(mk_undo, w.from, w.end);
    mk_changed += (LONG)w.changed;
    mk_undo = NULL;
    mk_last.marked = (u32)mk_marked; mk_last.changed = (u32)mk_changed;
    mstat.pages = mk_changed / MK_PER_PAGE + mstat.whole_pages;
    if (again) return;
    mk_new = 1;
    if (mk_cool_wanted) { mk_cool(0); mk_cool_wanted = 0; }
    mk_sum.saves++; mk_sum.marked += mk_marked; mk_sum.changed += mk_changed; mk_sum.save_ms += now_ms() - t;
}

/* Memory and shadow as they were `age` saves before the newest. (Of the newest itself there is a record too if an early pass has
 * been: the shadow is ahead of it.) beside: the GPU's thread may still have work, up to gmark. host: the rest that a load has to
 * do; done here too (1), unless pages came or went between the states. */
static int mk_load(int beside, u64 gmark, int age, void (*const *host)(void *), LONG nhost, void *arg) {
    double t0 = now_ms();
    ld_gpu_wait_ms = 0;
    mk_marked = mk_changed = 0;
    mk_early_ran = 0;
    mk_layout(0);
    int pages = 0;   /* (a page came or went between those states: record by record, the newest first) */
    u32 blocks = 0;
    for (int a = 0; a <= age; a++) { pages |= a && slot_undo(a)->n != 0; blocks += slot_undo(a)->bn; }
    mk_direct = !pages;
    /* (as good as always: at most one record has blocks, the last one filled) All at once. */
    int with = -1, one = 1;
    for (int a = 0; a <= age; a++) if (slot_undo(a)->bn || slot_undo(a)->n) { one &= with < 0 && slot_undo(a) == mk_noted_in && !(a == 0 && slot_undo(a)->n); with = a; }
    mk_kept = 0;
    if (one && !(beside && gpu_queue_done_count() < gmark)) {
        if (pages) undo_apply(slot_undo(with), 0);
        mk_kept = with == age && !pages;
        mk_direct = 1;
        mk_new = !mk_kept;
        mk_later = mk_several = 0;
        if (with < 0) { mk_epoch++; mk_noted_in = NULL; }   /* (`bnoted` says nothing; invalidate stale pointer) */
        mk_shares();
        if (with >= 0) { mk_record = slot_undo(with); mk_first(mk_kept ? mk_kept_part : mk_record_part, (mk_record->bn + MK_BATCH - 1) / MK_BATCH); }
        mk_with(host, nhost, arg);
        mk_open(mk_back_page, 0);
        mk_close(0);
        mk_first_do = NULL;
        mk_beside.n = 0;
        mstat.pages = mk_changed / MK_PER_PAGE + mstat.whole_pages;
        mstat.ms = now_ms() - t0;
        return 1;
    }
    if (pages) nhost = 0;   /* (after the last record) */
    const int first = blocks > 4096;   /* (beside the larger piece of work) */
    if (first) mk_with(host, nhost, arg);
    mk_later = beside && gpu_queue_done_count() < gmark;
    mk_records(pages ? 0 : age, 0);
    mk_later = beside && gpu_queue_done_count() < gmark;
    mk_beside.n = 0;
    mk_back(host, first ? 0 : nhost, arg);
    if (mk_later) {
        double t = now_ms();
        gpu_queue_wait(gmark);
        ld_gpu_wait_ms = now_ms() - t;
        mk_later = 0;
        mk_back(NULL, 0, NULL);
    }
    for (int a = 1; a <= age && pages; a++) {
        undo_apply(slot_undo(a), 0);
        mk_records(a, a);
        mk_back(NULL, 0, NULL);
    }
    mstat.pages = mk_changed / MK_PER_PAGE + mstat.whole_pages;
    mstat.ms = now_ms() - t0 - ld_gpu_wait_ms;
    return !pages;
}

/* (the GPU's thread, gdef_apply) Bytes [a, a + n) of guest memory, written by the work queued before the save now done, are
 * that state's. 0: the record had no room. */
static int mk_gpu_bytes(Undo *u, u64 a, u64 n, Mk *w) {
    int ok = 1;
    for (const u64 to = a + n; a < to;) {
        const u64 next = (a | (RT_MARK_BLOCK - 1)) + 1, e = next < to ? next : to;
        Chunk *c = chunk_of(G2V(a), 0);
        if (c && is_present(c, (u32)((a - (u64)(uintptr_t)c->base) >> 12))) {
            mk_ensure_slab(a);
            const u64 at = a - (u64)(uintptr_t)c->base;
            ok &= mk_note(u, c, (u32)(at >> RT_MARK_SHIFT), w);
            memcpy(c->copy + at, G2H(a), (size_t)(e - a));
        }
        a = e;
    }
    return ok;
}

/* (for the checks, SSBU_RB_CHECKLOAD) Whether a block will be looked at: by its mark, or by that of a load (mk_keep). */
static int mk_waits(u32 at) {
    const Chunk *h = mk_chunk(at);
    return mk_is_hot(at) && (rt_marks[at] || (h && h->taken[at % MK_BLOCKS / 64] >> (at & 63) & 1));
}
/* Whether page k of the chunk differs from the shadow where no mark says so. */
static int mk_unmarked(const Chunk *c, u32 k) {
    const u32 at = (u32)(((u64)(uintptr_t)c->base - RT_MARKED) >> RT_MARK_SHIFT) + k * MK_PER_PAGE;
    const u8 *p = c->base + ((size_t)k << 12), *q = c->copy + ((size_t)k << 12);
    for (u32 i = 0; i < 0x1000; i++) {
        const u32 b = at + (i >> RT_MARK_SHIFT);
        if (p[i] != q[i] && !mk_waits(b) && !((i & (RT_MARK_BLOCK - 1)) < RT_MARK_BEYOND && b && mk_waits(b - 1))) return 1;
    }
    return 0;
}

/* (SSBU_RB_CHECKLOAD=3) After every save and load, all memory whose marks are looked at is compared with the shadow, by all copy
 * threads: some milliseconds, so that a whole fight can be checked. What differs and has no mark a little later is a write that
 * nobody told us of, or a mark taken back too early. */
static struct { u32 at[256]; volatile LONG n; long long times, bad; } mk_found;
static void mk_compare_page(u32 i, Mk *w) {
    (void)w;
    const u32 at = mk_hot[i] << 12;
    const Chunk *c = mk_chunk(at);
    for (u32 b = at % MK_BLOCKS, e = b + 4096; c && b < e; b += MK_PER_PAGE) {
        if (!is_present(c, b / MK_PER_PAGE) || mk_same(c->base + ((size_t)b << RT_MARK_SHIFT), c->copy + ((size_t)b << RT_MARK_SHIFT), 0x1000)) continue;
        for (u32 k = b; k < b + MK_PER_PAGE; k++) {
            if (mk_same(c->base + ((size_t)k << RT_MARK_SHIFT), c->copy + ((size_t)k << RT_MARK_SHIFT), RT_MARK_BLOCK)) continue;
            const LONG n = InterlockedIncrement(&mk_found.n) - 1;
            if (n < 256) mk_found.at[n] = at - at % MK_BLOCKS + k;
        }
    }
}
static void mk_check(const char *when) {
    mk_found.n = 0;
    mk_each(mk_compare_page, (u32)mk_nhot, 1);
    mk_found.times++;
    if (mk_found.n) Sleep(1);   /* (the GPU's thread writes, then marks) */
    for (LONG i = 0; i < mk_found.n && i < 256; i++) {
        const u32 at = mk_found.at[i], b = at % MK_BLOCKS;
        const Chunk *c = mk_chunk(at);
        const u8 *now = c->base + ((size_t)b << RT_MARK_SHIFT), *was = c->copy + ((size_t)b << RT_MARK_SHIFT);
        u32 o = 0, m = 0, end = 0;
        while (o < RT_MARK_BLOCK && now[o] == was[o]) o++;
        for (u32 k = o; k < RT_MARK_BLOCK; k++) if (now[k] != was[k]) { m++; end = k + 1; }
        if (!m || mk_waits(at) || (end <= RT_MARK_BEYOND && at && mk_waits(at - 1))) continue;
        if (mk_found.bad++ < 40) fprintf(stderr, "[rb] check: %s %lld: %#llx differs without a mark (%u bytes; the first is %#x, was %#x)%s\n", when, mk_found.times,
                                         (unsigned long long)(uintptr_t)(now + o), m, now[o], was[o], is_gpu_page(now) ? ", the GPU's memory" : "");
    }
    if (mk_found.times % 1000 == 0) fprintf(stderr, "[rb] check: %lld times, %lld blocks without a mark\n", mk_found.times, mk_found.bad);
}
/* And of every page of it there is a sum with each state, taken from the shadow at the save, and compared with memory at the load
 * that goes back to it. (The GPU's own pages only if the save waited for the GPU: SSBU_RB_SAVE_GPU=wait.) */
typedef struct MkSums { u32 pages; int gpu; u64 sum[]; } MkSums;
#define MK_GPU_SUM 2u
static MkSums *mk_sums;
static int mk_sums_load;
static long long mk_sums_bad;
static void mk_sum_page(u32 i, Mk *w) {
    (void)w;
    const u32 at = mk_hot[i] << 12;
    const Chunk *c = mk_chunk(at);
    for (u32 q = 0; q < 256; q++) {
        const u32 page = at % MK_BLOCKS / MK_PER_PAGE + q;
        u64 h = 0;   /* (not there) */
        if (c && is_present(c, page))
            h = !mk_sums->gpu && is_gpu_page(c->base + ((size_t)page << 12)) ? MK_GPU_SUM : sm_page_hash((mk_sums_load ? c->base : c->copy) + ((size_t)page << 12)) | 1;
        u64 *to = &mk_sums->sum[i * 256 + q];
        if (!mk_sums_load) *to = h;
        else if (*to != h && *to != MK_GPU_SUM && h != MK_GPU_SUM) {   /* (it can have become the GPU's since) */
            if (InterlockedIncrement64((volatile LONG64 *)&mk_sums_bad) <= 40)
                fprintf(stderr, "[rb] check: load %lld: page %#llx is not as at the save\n", mk_found.times, (unsigned long long)(uintptr_t)(c ? c->base + ((size_t)page << 12) : NULL));
        }
    }
}
static MkSums *mk_sums_take(int gpu) {
    mk_sums = malloc(sizeof *mk_sums + (size_t)mk_nhot * 256 * 8);
    if (!mk_sums) return NULL;
    mk_sums->pages = (u32)mk_nhot;
    mk_sums->gpu = gpu;
    mk_sums_load = 0;
    mk_each(mk_sum_page, mk_sums->pages, 1);
    return mk_sums;
}
static void mk_sums_check(MkSums *m) {
    static long long loads_seen;
    if (!m || m->pages > (u32)mk_nhot) return;
    mk_sums = m;
    mk_sums_load = 1;
    mk_each(mk_sum_page, m->pages, 1);
    if (++loads_seen % 100 == 0) fprintf(stderr, "[rb] check: %lld loads, %lld pages not as at the save\n", loads_seen, mk_sums_bad);
}
