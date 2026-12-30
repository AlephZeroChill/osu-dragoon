/* fstest <folder> reads (part of fstest.c, Linux on x86-64): the game's reads during rollback (runtime/hle_fs_reads.h).
 *
 * Threads stand in for the game's. They read files whose every byte is known, and stop during a hold: in a read, or between two.
 * This is as with the game (hle_rb_state.c): a save keeps each thread's stack from where it stopped, and its memory; a load puts
 * both back, and the thread goes on from there. What each read returned is compared with what is in the file.
 *
 * Prints what it found, one "<name> <number>" a line; tests/test_fs_reads.py knows what they should be. */
#include <setjmp.h>
#include <ucontext.h>

#define BIG (24u << 20)            /* the made-up game's one file */
#define READERS 4
#define ROOM (3u << 20)            /* the most read at once */
#define ZEROS (5000001ull + 7000003)   /* where the game's file has a layer of zeros, and how many */
#define ZEROS_N 300000ull
/* Byte i of the game's file (which 0), or of one of the PC's (1) */
static u8 byte_at(u64 i, int which) { if (!which && i - ZEROS < ZEROS_N) return 0; u64 x = (i + 1) * 0x9E3779B97F4A7C15ull + (u64)which; x ^= x >> 29; x *= 0xBF58476D1CE4E5B9ull; return (u8)(x >> 56); }

/* ---- the stand-in for the guest's threads ---- */
typedef struct Saved { int ok; jmp_buf at; Cpu cpu; u8 *low, *stack; size_t n; u8 *memory; } Saved;
typedef struct Reader {
    Cpu cpu;
    u8 *memory;                    /* ROOM bytes of "guest memory" */
    u8 *base;                      /* of its stack */
    u8 *low;                       /* its stack down to where it stopped */
    jmp_buf at;
    volatile int stopped, load;
    volatile u32 passes;           /* odd: it runs */
    Saved saved;
    u64 reads, wrong, seed;        /* (not part of a state: after a load it reads something else) */
    ucontext_t scratch;
    u8 *scratch_stack;
} Reader;
static Reader readers[READERS];
static __thread Reader *me;
static volatile int holding;
static u64 loads_in_read;          /* loads that put a thread back into a read */

static void put_back(void) {   /* (on the scratch stack) */
    Reader *r = me;
    memcpy(r->saved.low, r->saved.stack, r->saved.n);
    r->load = 0;
    longjmp(r->saved.at, 1);
}
static __attribute__((noinline)) void stop(void) {
    u8 *sp;
    __asm__ volatile("mov %%rsp, %0" : "=r"(sp));
    me->low = sp - 128;
    setjmp(me->at);
    /* (a load goes on here) */
    if (me->passes & 1) { printf("FAIL: a thread stops, and hasn't said that it waits\n"); exit(4); }
    __atomic_store_n(&me->stopped, 1, __ATOMIC_SEQ_CST);
    while (holding) {
        if (me->load) {
            me->stopped = 0;
            getcontext(&me->scratch);
            me->scratch.uc_stack.ss_sp = me->scratch_stack; me->scratch.uc_stack.ss_size = 256 << 10; me->scratch.uc_link = NULL;
            makecontext(&me->scratch, put_back, 0);
            setcontext(&me->scratch);
        }
        usleep(20);
    }
    me->stopped = 0;
}
int kernel_rb_park_guest(void *kthread) {
    if (!holding) return 0;
    if (kthread) stop();
    return 1;
}
void kernel_rb_pass(void *kthread) { ((Reader *)kthread)->passes++; }

/* ---- a hold, a save, a load ---- */
static double hold(void) {   /* how long it took (ms) */
    double t = fr_ms();
    holding = 1;
    __sync_synchronize();
    if (kernel_rb_wake_hook_fs) kernel_rb_wake_hook_fs();
    for (int i = 0; i < READERS; i++) while (!readers[i].stopped) usleep(10);
    return fr_ms() - t;
}
static void go(void) { holding = 0; for (int i = 0; i < READERS; i++) while (readers[i].stopped) usleep(10); }
static void *state;
static u64 state_mark;
static void save(void) {
    free(state);
    state_mark = fs_rb_mark();
    state = fs_rb_save();
    for (int i = 0; i < READERS; i++) {
        Reader *r = &readers[i];
        Saved *s = &r->saved;
        s->low = r->low; s->n = (size_t)(r->base - r->low);
        s->stack = realloc(s->stack, s->n);
        memcpy(s->stack, s->low, s->n);
        memcpy(s->at, r->at, sizeof s->at);
        if (!s->memory) s->memory = malloc(ROOM);
        memcpy(s->memory, r->memory, ROOM);
        s->cpu = r->cpu;
        s->ok = 1;
    }
}
static int load(void) {
    if (!readers[0].saved.ok || fs_rb_closed_since(state_mark, state)) return 0;
    fs_rb_load(state, state_mark);
    for (int i = 0; i < READERS; i++) {
        Reader *r = &readers[i];
        memcpy(r->memory, r->saved.memory, ROOM);
        r->cpu = r->saved.cpu;
        loads_in_read += r->cpu.x[30];
        r->load = 1;
        while (r->load || !r->stopped) usleep(10);
    }
    return 1;
}

/* ---- a thread's work ---- */
static u32 r_call(Reader *r, void (*fn)(Cpu *), u64 a0, u64 a1, u64 a2, u64 a3) {
    r->cpu.x[0] = a0; r->cpu.x[1] = a1; r->cpu.x[2] = a2; r->cpu.x[3] = a3;
    fn(&r->cpu);
    return (u32)r->cpu.x[0];
}
static u64 r_random(Reader *r) { r->seed ^= r->seed << 13; r->seed ^= r->seed >> 7; r->seed ^= r->seed << 17; return r->seed; }
static void r_between(void) { if (holding) { me->passes++; stop(); me->passes++; } }
static u64 r_open(Reader *r, int which) {   /* 0: of the game's, 1: a file of the PC's */
    u64 *h = (u64 *)r->memory;
    if (r_call(r, hle__ZN2nn2fs8OpenFileEPNS0_10FileHandleEPKci, H2G(h), H2G(which ? "cache:/big.bin" : "rom:/big.bin"), OPEN_READ, 0)) { printf("open failed\n"); exit(4); }
    return *h;
}
static void r_read(Reader *r, u64 h, int which, u64 at, u64 size) {
    r->cpu.x[30] = 1;   /* (for the count of loads into a read) */
    u32 e = r_call(r, hle__ZN2nn2fs8ReadFileENS0_10FileHandleElPvm, h, at, H2G(r->memory), size);
    r->cpu.x[30] = 0;
    u64 bad = e != 0;
    for (u64 i = 0; i < size && !bad; i++) bad = r->memory[i] != byte_at(at + i, which);
    __atomic_add_fetch(&me->reads, 1, __ATOMIC_SEQ_CST);
    __atomic_add_fetch(&me->wrong, bad, __ATOMIC_SEQ_CST);
}
static DWORD WINAPI reader_main(LPVOID p) {
    me = p;
    me->base = (u8 *)__builtin_frame_address(0) + 16;
    me->cpu.thread = me;
    me->passes = 1;
    static const u32 sizes[] = {1, 4095, 4096, 65536, 100000, 1u << 20, (1u << 20) + 1, ROOM};
    int which = (int)(me - readers) & 1;
    u64 h = r_open(me, which);
    for (;;) {
        r_between();
        u64 size = sizes[r_random(me) % 8], at = r_random(me) % (BIG - size);
        r_read(me, h, which, at, size);
        if (which && r_random(me) % 64 == 0) { r_between(); r_call(me, hle__ZN2nn2fs9CloseFileENS0_10FileHandleE, h, 0, 0, 0); h = r_open(me, which); }
    }
}

/* ---- files ---- */
static void put_file(const char *path, const void *data, size_t n) {
    HANDLE f = CreateFileA(path, GENERIC_WRITE, SHARE_ALL, NULL, CREATE_ALWAYS, 0, NULL);
    if (f == INVALID_HANDLE_VALUE || !write_all(f, data, (u32)n)) { printf("cannot write %s\n", path); exit(4); }
    CloseHandle(f);
}
/* The made-up game: one file in an image of four layers, of two source files and one of zeros, one source partly encrypted. */
static void reads_setup(void) {
    char a[700], b[700], map[700], path[700], text[4000];
    const u64 data = 0x200, size = data + BIG, l1 = data + 5000001, l2 = data + ZEROS, l3 = l2 + ZEROS_N;
    u8 *image = calloc(1, size), *second = malloc(size);
    u64 head[10] = {0x50, 0, 0, 0x50, 24, 0, 0, 0x68, 44, data};
    RomDir root = {0, NONE, NONE, 0, 0, 0};
    struct { u32 parent, sibling; u64 offset, size; u32 hash, name_len; char name[12]; } file = {0, NONE, 0, BIG, 0, 7, "big.bin"};
    memcpy(image, head, sizeof head); memcpy(image + 0x50, &root, sizeof root); memcpy(image + 0x68, &file, sizeof file);
    for (u64 i = 0; i < BIG; i++) image[data + i] = byte_at(i, 0);
    snprintf(a, sizeof a, "%s/data/a.bin", folder); snprintf(b, sizeof b, "%s/data/b.bin", folder); snprintf(map, sizeof map, "%s/data/layers", folder);
    RomLayer layers[4] = {{0, 0, 0, 0}, {l1, 777, 1, 0}, {l2, 0, LAYER_ZERO, 0}, {l3, l3, 0, 0}};
    memset(second, 0, size); memcpy(second + 777, image + l1, l2 - l1);
    RomCrypt k = {0};
    static const u8 key[16] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16}, ctr[8] = {8, 7, 6, 5, 4, 3, 2, 1};
    memcpy(k.rk[0], key, 16); rom_aes_key(k.rk); memcpy(k.ctr, ctr, 8);
    const u64 from = 1000003, to = 4000001;
    rom_aes_ctr(&k, from, second + from, to - from);
    put_file(a, image, size); put_file(b, second, 777 + (l2 - l1));
    struct { char magic[8]; u64 size; u32 n, zero; RomLayer l[4]; } m = {"SSBUROM1", size, 4, 0};
    memcpy(m.l, layers, sizeof layers);
    put_file(map, &m, sizeof m);
    snprintf(path, sizeof path, "%s/data/romfs.cfg", folder); snprintf(text, sizeof text, "layered\n%s\n%s\n%s\n", map, a, b); put_file(path, text, strlen(text));
    snprintf(path, sizeof path, "%s/data/romfs.crypt", folder);
    snprintf(text, sizeof text, "%s\t%llu\t%llu\t0\t0102030405060708090a0b0c0d0e0f10\t0807060504030201\n", b, (unsigned long long)from, (unsigned long long)to); put_file(path, text, strlen(text));
    for (u64 i = 0; i < BIG; i++) image[i] = byte_at(i, 1);
    snprintf(path, sizeof path, "%s/cache", folder); CreateDirectoryA(path, NULL);
    snprintf(path, sizeof path, "%s/cache/big.bin", folder); put_file(path, image, BIG);
    free(image); free(second);
}

static int reads(const char *what, int seconds) {
    rb_switch = 1;
    reads_setup();
    static u64 buffer[64];
    call(hle__ZN2nn2fs8MountRomEPKcPvm, G("rom"), G(buffer), sizeof buffer, 0, 0);
    call(hle__ZN2nn2fs17MountCacheStorageEPKc, G("cache"), 0, 0, 0, 0);
    fr_saved();   /* (a fight has begun) */
    for (int i = 0; i < READERS; i++) {
        Reader *r = &readers[i];
        r->memory = calloc(1, ROOM); r->scratch_stack = malloc(256 << 10); r->seed = 0x1234567 * (u64)(i + 1);
    }
    if (!strcmp(what, "bit-by-bit")) {   /* one thread reads a file from its start to its end, a little at a time, as music is */
        Reader *r = me = &readers[0];
        r->cpu.thread = r; r->passes = 1;
        u64 h = r_open(r, 1);
        const int fd = rt_fd_of(get_handle(h)->host);
        fsync(fd); posix_fadvise(fd, 0, 0, POSIX_FADV_DONTNEED);
        for (u64 at = 0; at < BIG; at += 65536) { fr_saved(); r_read(r, h, 1, at, 65536); usleep(2000); }
        printf("reads %llu\nwrong %llu\nmemory %lld\ndisk %lld\nahead %lld\n", (unsigned long long)r->reads, (unsigned long long)r->wrong, fr_sum.memory, fr_sum.disk, fr_sum.ahead);
        r_call(r, hle__ZN2nn2fs9CloseFileENS0_10FileHandleE, h, 0, 0, 0);
        int kept = 0;
        for (int i = 0; i < FR_RUNS; i++) kept += fr_runs[i].host != NULL;
        printf("kept %d\n", kept);
        return 0;
    }
    for (int i = 0; i < READERS; i++) CloseHandle(CreateThread(NULL, 0, reader_main, &readers[i], 0, NULL));
    double end = fr_ms() + seconds * 1000.0, longest = 0;
    u64 saves = 0, loads = 0, refused = 0, seed = 99;
    while (fr_ms() < end) {
        fr_saved();
        usleep(1000 + (useconds_t)(seed % 9000));
        seed = seed * 6364136223846793005ull + 1442695040888963407ull;
        double t = hold();
        if (t > longest) longest = t;
        if (seed >> 63) { save(); saves++; } else if (load()) loads++; else refused++;
        go();
    }
    hold();
    u64 n = 0, wrong = 0;
    for (int i = 0; i < READERS; i++) { n += readers[i].reads; wrong += readers[i].wrong; if (!readers[i].reads) printf("FAIL: thread %d read nothing\n", i); }
    printf("reads %llu\nwrong %llu\nsaves %llu\nloads %llu\nrefused %llu\nloads_in_read %llu\nlongest_hold %.1f\nheld %lld\nslow %lld\n", (unsigned long long)n, (unsigned long long)wrong, (unsigned long long)saves,
           (unsigned long long)loads, (unsigned long long)refused, (unsigned long long)loads_in_read, longest, fr_sum.held, fr_sum.slow);
    char text[600];
    if (fs_rb_reads_report(text, sizeof text)) printf("report %s\n", text);
    fflush(stdout);
    _exit(0);
}
