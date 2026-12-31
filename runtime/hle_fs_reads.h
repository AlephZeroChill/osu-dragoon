/* The game's reads during rollback (part of hle_fs.c).
 *
 * A savestate and a load stop every guest thread (hle_rb_state.c hold). A thread in the middle of a read from the disk can't
 * stop, so all the others waited for it, the sound's mixer with them: a read is most often done in 1 to 9 ms, but once in a few
 * minutes a disk takes 100 ms and more for one, and then the sound broke off. So the guest's thread doesn't read from the
 * disk itself:
 *  - What the system has in memory it copies at once (Linux: rt_read_now, which never waits for the disk).
 *  - Anything else a helper thread reads, into memory of its own. The guest's thread waits, and a hold stops it there as in the
 *    kernel's waits (as hle_net.c's do). Then it copies the bytes itself: only guest threads write here, and only while they run.
 * A load puts a thread's stack back, so one can wait again for a read it had before, or find its helper at a later one. So a
 * read goes by what it asks for: the same bytes are the same read, done or not, and anything else is asked for again. (Of the
 * PC's own files, which can change, nothing read before a load counts after it.)
 * A big read goes in pieces of a megabyte, and a hold can come between two.
 *
 * READING AHEAD. The music comes from the disk a little at a time, every few seconds, and a disk that has had nothing to do for
 * some 0.2 s takes 8 ms for the first read after it. So where a file is read bit by bit, one after the other, a thread reads
 * what comes next, up to a megabyte, and the system keeps it in memory. (posix_fadvise would ask the system to do it by itself,
 * but was seen to take 9 ms to return.)
 *
 * SSBU_RB_READS=0: the game's threads read by themselves, as before, and nothing is read ahead. SSBU_RB_READ_AHEAD=0: only the
 * latter. Neither does anything without rollback. SSBU_RB_TEST_SLOW_READS=<ms> (tests): each read in a fight takes that much
 * longer, the first time. */
#define FR_PIECE (1u << 20)        /* read at once */
#define FR_HELPERS 16              /* threads of the game that read, at most (one more reads by itself) */
#define FR_RUNS 8                  /* files read bit by bit at a time */
#define FR_AHEAD (1u << 20)        /* read ahead at most */
#define FR_AHEAD_PIECE (256u << 10)
#define FR_GAP (64u << 10)         /* left out between two reads that still follow each other */
#define FR_SLOW_MS 5.0             /* from here on the log names a read in a fight */

int kernel_rb_park_guest(void *kthread);   /* (kernel.c) */
void kernel_rb_pass(void *kthread);
extern void (*kernel_rb_wake_hook_fs)(void);

/* A thread of the game that reads, and its helper, which it keeps for good (under fr_lock) */
enum { FR_NOTHING, FR_ASKED, FR_READING, FR_READ };
#define FR_PENDING (-1)
typedef struct FrHelper {
    void *owner;                   /* NULL: free */
    int state, ok;
    int old;                       /* it reads for a time that a load has undone */
    HANDLE host; u64 at; u32 size; /* what it reads: of a host file, or (host NULL) of the RomFS image */
    u8 *data;                      /* FR_PIECE */
    u32 done_ev;                   /* kernel event signaled when a piece finishes (non-blocking KThread yield) */
    /* Multi-piece retry resume cursor for non-blocking ReadFile retry */
    HANDLE cur_host; u64 cur_at, cur_size, cur_done; u8 *cur_buf;
    CONDITION_VARIABLE asked, done;
} FrHelper;
static FrHelper fr_helpers[FR_HELPERS];
static SRWLOCK fr_lock = SRWLOCK_INIT;

/* A file read bit by bit (under fr_lock) */
typedef struct FrRun {
    HANDLE host;
    u64 next;                      /* where the game's reads have come to */
    u64 ahead, want;               /* read ahead to here, and to be */
    u64 used;                      /* (the one used last has the highest; 0: none yet) */
} FrRun;
static FrRun fr_runs[FR_RUNS];
static CONDITION_VARIABLE fr_ahead_asked, fr_ahead_done;
static HANDLE fr_ahead_host;       /* the host file that is being read ahead now */
static u64 fr_clock;
static int fr_ahead_up;            /* 1: its thread is there, -1: there is none */

/* The reads of the fight, for the log at its end (under fr_lock) */
static struct { long long reads, bytes, memory, disk, slow, held, ahead; u64 least, most; double worst, ahead_worst; } fr_sum;
static volatile double fr_saved_ms;   /* when the newest savestate was made */

static double fr_ms(void) {
    static LARGE_INTEGER f;
    LARGE_INTEGER t;
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&t);
    return (double)t.QuadPart * 1000.0 / (double)f.QuadPart;
}
static void fr_saved(void) { fr_saved_ms = fr_ms(); }
static int fr_fight(void) { return fr_saved_ms > 0 && fr_ms() - fr_saved_ms < 1000; }   /* (one is made every few frames) */
static int fr_switch(const char *name) { const char *e = getenv(name); return !(e && *e == '0'); }
static int fr_on(void) { static int on = -1; if (on < 0) on = fr_switch("SSBU_RB_READS"); return on; }
static int fr_ahead_on(void) { static int on = -1; if (on < 0) on = fr_switch("SSBU_RB_READ_AHEAD"); return on; }

/* (SSBU_RB_TEST_SLOW_READS) Whether a read is to be slow: in a fight, and not one of the last 256 again. */
static double fr_test_ms(void) { static double ms = -1; if (ms < 0) { const char *e = getenv("SSBU_RB_TEST_SLOW_READS"); ms = e ? atof(e) : 0; } return ms; }
static u64 fr_test_last[256][2];
static int fr_test_slow(u64 at, u64 size) {
    if (fr_test_ms() <= 0 || !fr_fight()) return 0;
    for (int i = 0; i < 256; i++) if (fr_test_last[i][0] == at && fr_test_last[i][1] == size) return 0;
    return 1;
}
static void fr_test_wait(u64 at, u64 size) {
    static volatile LONG n;
    if (!fr_test_slow(at, size)) return;
    Sleep((DWORD)fr_test_ms());
    u32 i = (u32)InterlockedIncrement(&n) % 256;
    fr_test_last[i][0] = at; fr_test_last[i][1] = size;
}

/* From the disk, by whatever thread */
static int fr_source(HANDLE host, u64 at, void *buf, u64 size) {
    fr_test_wait(at, size);
    return host ? pread_all(host, at, buf, size) : rom_read(at, buf, size);
}

static DWORD WINAPI fr_helper_main(LPVOID p) {
    FrHelper *r = p;
    SetThreadDescription(GetCurrentThread(), L"file reads");
    AcquireSRWLockExclusive(&fr_lock);
    for (;;) {
        while (r->state != FR_ASKED) SleepConditionVariableSRW(&r->asked, &fr_lock, INFINITE, 0);
        r->state = FR_READING;
        ReleaseSRWLockExclusive(&fr_lock);
        double t = fr_ms();
        int ok = fr_source(r->host, r->at, r->data, r->size);
        t = fr_ms() - t;
        int slow = t >= FR_SLOW_MS && fr_fight();
        if (slow)
            fprintf(stderr, "[fs] slow read: %.1f ms for %u bytes at %#llx of %s\n", t, r->size, (unsigned long long)r->at, r->host ? "a mod's file" : "the game's data");
        AcquireSRWLockExclusive(&fr_lock);
        if (fr_fight()) { fr_sum.disk++; fr_sum.slow += slow; if (t > fr_sum.worst) fr_sum.worst = t; }
        r->ok = ok;
        r->state = FR_READ;
        u32 ev = r->done_ev;
        WakeAllConditionVariable(&r->done);
        if (ev) { ReleaseSRWLockExclusive(&fr_lock); kernel_signal_event(ev); AcquireSRWLockExclusive(&fr_lock); }
    }
}

/* The helper of a guest thread, NULL when there is none for it. (under fr_lock) */
static FrHelper *fr_helper(void *kthread) {
    int i = 0;
    while (i < FR_HELPERS && fr_helpers[i].owner != kthread && fr_helpers[i].owner) i++;
    if (i == FR_HELPERS) return NULL;
    FrHelper *r = &fr_helpers[i];
    if (r->owner) return r;
    if (!r->data && !(r->data = malloc(FR_PIECE))) return NULL;
    if (!r->done_ev) r->done_ev = kernel_create_event();
    HANDLE t = CreateThread(NULL, 0, fr_helper_main, r, 0, NULL);
    if (!t) return NULL;
    CloseHandle(t);
    r->owner = kthread;
    return r;
}

/* (kernel.c kernel_rb_wake_all) A hold: whoever waits here looks again. */
static void fr_wake(void) {
    AcquireSRWLockExclusive(&fr_lock);
    ReleaseSRWLockExclusive(&fr_lock);
    for (int i = 0; i < FR_HELPERS; i++) WakeAllConditionVariable(&fr_helpers[i].done);
    WakeAllConditionVariable(&fr_ahead_done);
}

/* A guest thread waits, as in hle_net.c's wait_activity: it stops there during a hold, without the lock. Its caller looks at what
 * it waits for again, and after a hold that was a load that may be something else. (under fr_lock) */
static void fr_wait(void *kthread, CONDITION_VARIABLE *cv) {
    if (kernel_rb_park_guest(NULL)) {
        fr_sum.held++;
        ReleaseSRWLockExclusive(&fr_lock);
        kernel_rb_pass(kthread);
        kernel_rb_park_guest(kthread);
        kernel_rb_pass(kthread);
        AcquireSRWLockExclusive(&fr_lock);
        return;
    }
    kernel_rb_pass(kthread);
    SleepConditionVariableSRW(cv, &fr_lock, INFINITE, 0);
    kernel_rb_pass(kthread);
}

/* (fs_rb_load) */
static void fr_loaded(void) {
    AcquireSRWLockExclusive(&fr_lock);
    for (int i = 0; i < FR_HELPERS; i++) if (fr_helpers[i].host) fr_helpers[i].old = 1;
    ReleaseSRWLockExclusive(&fr_lock);
}

/* Guest memory [buf, buf + size) from the disk, through this thread's helper.
 * Returns 1 on success, 0 on error, or FR_PENDING if the KThread yielded for retry. */
static int fr_fetch(Cpu *c, HANDLE host, u64 at, u8 *buf, u32 size) {
    void *kthread = c ? c->thread : NULL;
    AcquireSRWLockExclusive(&fr_lock);
    FrHelper *r = fr_helper(kthread);
    if (!r) { ReleaseSRWLockExclusive(&fr_lock); return fr_source(host, at, buf, size); }
    for (;;) {
        u64 seq = r->done_ev ? kernel_event_seq(r->done_ev) : 0;
        int same = r->host == host && r->at == at && r->size == size;
        if (r->state == FR_READ && same && !r->old) break;
        if (r->state != FR_READING && !(r->state == FR_ASKED && same)) {   /* (at first, or after a load: what it was asked for isn't wanted any more) */
            r->host = host; r->at = at; r->size = size;
            r->state = FR_ASKED; r->old = 0;
            WakeConditionVariable(&r->asked);
        }
        u32 ev = r->done_ev;
        if (c && ev) {
            ReleaseSRWLockExclusive(&fr_lock);
            if (kernel_yield_retry_seq(c, ev, seq, ~0ull)) return FR_PENDING;
            AcquireSRWLockExclusive(&fr_lock);
            continue;
        }
        fr_wait(kthread, &r->done);
    }
    int ok = r->ok;
    ReleaseSRWLockExclusive(&fr_lock);
    /* (no hold from here on until the bytes are there: this thread runs. What was read stays the helper's until then) */
    if (ok) { rb_guest_writing(buf, size); memcpy(buf, r->data, size); }
    AcquireSRWLockExclusive(&fr_lock);
    r->state = FR_NOTHING;   /* (a file of the PC's may be another one the next time) */
    ReleaseSRWLockExclusive(&fr_lock);
    return ok;
}

/* Guest memory [buf, buf + size) from what the system has in memory. 0: not all of it is there. */
static int fr_memory(HANDLE host, u64 at, u8 *buf, u32 size) {
    int ok = 0;
#ifdef PREAD_NOW
    if (fr_test_slow(at, size)) return 0;
    pread_now = 1;
    ok = host ? pread_all(host, at, buf, size) : rom_read(at, buf, size);
    pread_now = 0;
#endif
    return ok;
}

/* ---- reading ahead ---- */
static DWORD WINAPI fr_ahead_main(LPVOID p) {
    (void)p;
    SetThreadDescription(GetCurrentThread(), L"file reads ahead");
    static u8 data[FR_AHEAD_PIECE];
    AcquireSRWLockExclusive(&fr_lock);
    for (;;) {
        FrRun *r = NULL;
        for (int i = 0; i < FR_RUNS; i++) if (fr_runs[i].ahead < fr_runs[i].want && (!r || fr_runs[i].used > r->used)) r = &fr_runs[i];
        if (!r) { SleepConditionVariableSRW(&fr_ahead_asked, &fr_lock, INFINITE, 0); continue; }
        HANDLE host = r->host;
        u64 at = r->ahead, n = r->want - at < FR_AHEAD_PIECE ? r->want - at : FR_AHEAD_PIECE;
        r->ahead += n;
        fr_ahead_host = host;
        ReleaseSRWLockExclusive(&fr_lock);
        double t = fr_ms();
        int ok = host ? pread_all(host, at, data, n) : rom_read(at, data, n);
        t = fr_ms() - t;
        AcquireSRWLockExclusive(&fr_lock);
        fr_ahead_host = NULL;
        WakeAllConditionVariable(&fr_ahead_done);
        if (ok && fr_fight()) { fr_sum.ahead++; if (t > fr_sum.ahead_worst) fr_sum.ahead_worst = t; }
    }
}

/* The game reads [at, at + size) of a file that ends at `end`. */
static void fr_note(HANDLE host, u64 at, u64 size, u64 end) {
    if (!fr_ahead_on() || size >= FR_AHEAD) return;
    AcquireSRWLockExclusive(&fr_lock);
    FrRun *r = NULL, *oldest = &fr_runs[0];
    for (int i = 0; i < FR_RUNS; i++) {
        FrRun *x = &fr_runs[i];
        if (x->used < oldest->used) oldest = x;
        if (x->used && x->host == host && at + size + FR_AHEAD > x->next && at <= x->next + FR_GAP && (!r || x->used > r->used)) r = x;
    }
    if (!r) *(r = oldest) = (FrRun){ .host = host, .next = at + size, .ahead = at + size, .want = at + size };   /* (nothing says yet that more follows) */
    else if (at + size > r->next) {   /* (else the same once more, after a load) */
        r->next = at + size;
        if (r->ahead < r->next) r->ahead = r->next;
        if (r->want < r->next + FR_AHEAD / 2) r->want = r->next + FR_AHEAD < end ? r->next + FR_AHEAD : end;
        if (r->ahead < r->want) {
            if (!fr_ahead_up) {
                HANDLE t = CreateThread(NULL, 0, fr_ahead_main, NULL, 0, NULL);
                fr_ahead_up = t ? 1 : -1;
                if (t) CloseHandle(t);
            }
            WakeConditionVariable(&fr_ahead_asked);
        }
    }
    r->used = ++fr_clock;
    ReleaseSRWLockExclusive(&fr_lock);
}

/* ---- what hle_fs.c calls ---- */
/* Whether a guest thread's read of this file goes through here: a file of the game's or of the PC's that nothing writes to. */
static int fr_wanted(const Cpu *c, const Handle *h) {
    if (!c->thread || !fr_on() || h->accessor || (h->mode & OPEN_WRITE) || h->system_save || h->names) return 0;
    int kind = 0;
    EnterCriticalSection(&lock);
    for (int m = 0; m < 16 && !kind; m++) if (mounts[m].id == h->mount) kind = mounts[m].kind;
    LeaveCriticalSection(&lock);
    return kind == M_ROM || (kind == M_HOST && h->host);
}

/* Reads [at, at + size) of a file that ends at `end` into guest memory.
 * Returns 1 on success, 0 on error, FR_PENDING if the KThread yielded for retry. */
static int fr_read(Cpu *c, HANDLE host, u64 at, u8 *buf, u64 size, u64 end) {
    void *kthread = c ? c->thread : NULL;
    long long memory = 0;
    int ok = 1;
    u64 done = 0;
    AcquireSRWLockExclusive(&fr_lock);
    FrHelper *r = fr_helper(kthread);
    if (r && r->cur_host == host && r->cur_at == at && r->cur_buf == buf && r->cur_size == size && r->cur_done <= size) {
        done = r->cur_done;
    } else if (r) {
        r->cur_host = host; r->cur_at = at; r->cur_buf = buf; r->cur_size = size; r->cur_done = 0;
    }
    ReleaseSRWLockExclusive(&fr_lock);
    if (done == 0) fr_note(host, at, size, end);
    while (done < size && ok == 1) {
        u32 n = size - done < FR_PIECE ? (u32)(size - done) : FR_PIECE;
        if (fr_memory(host, at + done, buf + done, n)) memory++;
        else {
            ok = fr_fetch(c, host, at + done, buf + done, n);
            if (ok == FR_PENDING) return FR_PENDING;
        }
        if (ok == 1) {
            rt_wrote(H2G(buf + done), n);   /* (now: a save may come before the next piece) */
            done += n;
            if (r) { AcquireSRWLockExclusive(&fr_lock); r->cur_done = done; ReleaseSRWLockExclusive(&fr_lock); }
        }
    }
    if (r) { AcquireSRWLockExclusive(&fr_lock); r->cur_size = 0; r->cur_done = 0; ReleaseSRWLockExclusive(&fr_lock); }
    if (fr_fight()) {
        AcquireSRWLockExclusive(&fr_lock);
        if (!fr_sum.reads++ || size < fr_sum.least) fr_sum.least = size;
        if (size > fr_sum.most) fr_sum.most = size;
        fr_sum.bytes += (long long)size; fr_sum.memory += memory;
        ReleaseSRWLockExclusive(&fr_lock);
    }
    return ok;
}

/* A host file is about to be closed. A load can have taken the game's thread away from a read, which goes on all the same. */
static void fr_closing(void *kthread, HANDLE host) {
    if (!host || !kthread || !fr_on()) return;
    AcquireSRWLockExclusive(&fr_lock);
    for (int i = 0; i < FR_RUNS; i++) if (fr_runs[i].host == host) fr_runs[i] = (FrRun){ 0 };
    for (int i = 0; i < FR_HELPERS; i++) {
        FrHelper *r = &fr_helpers[i];
        while (r->host == host && (r->state == FR_ASKED || r->state == FR_READING)) fr_wait(kthread, &r->done);
        if (r->host == host) { r->state = FR_NOTHING; r->host = NULL; }   /* (the next file can have the same handle) */
    }
    while (fr_ahead_host == host) fr_wait(kthread, &fr_ahead_done);
    ReleaseSRWLockExclusive(&fr_lock);
}

/* (hle_rb_core.c, at a fight's end) What its reads were like, and a new start. 0: there were none. */
int fs_rb_reads_report(char *out, size_t size) {
    AcquireSRWLockExclusive(&fr_lock);
    int any = fr_sum.reads != 0;
    if (any)
        snprintf(out, size, "%lld of %llu to %llu bytes, %.1f MB in all; %lld pieces were in memory, %lld came from the disk (%lld took %.0f ms or more, the longest %.1f ms); "
                 "%lld times a save or a load came during one; %lld pieces read ahead (the longest %.1f ms)",
                 fr_sum.reads, (unsigned long long)fr_sum.least, (unsigned long long)fr_sum.most, fr_sum.bytes / 1048576.0, fr_sum.memory, fr_sum.disk, fr_sum.slow, FR_SLOW_MS, fr_sum.worst,
                 fr_sum.held, fr_sum.ahead, fr_sum.ahead_worst);
    memset(&fr_sum, 0, sizeof fr_sum);
    ReleaseSRWLockExclusive(&fr_lock);
    return any;
}
