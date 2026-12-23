/* Guest code, run by Dragoon (runtime/dragoon_run.h, docs/DRAGOON.md).
 *
 * Only guest code runs inside of dragoon_run. When it comes to a native function, dragoon_run returns, and the function is
 * called from here. So a native function may do what it always could: call guest code (which is another run, deeper on the host's
 * stack), switch fibers, wait, or never come back.
 *
 * A run ends when the guest is back at the address that x30 had, with the stack pointer it had. This is a real address of the
 * game's code if a wrapper calls the original (HLE_WRAP): the game's unwinder must find it on the stack. */
#include <dragoon.h>
#include <pthread.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/uio.h>
#include <unistd.h>

#include "dragoon_run.h"
#include "fight_test.h"
#include "cores.h"

extern "C" {
_Noreturn void rt_fatal(const char *fmt, ...);
void rt_unwind_jumpto(Cpu *c);
void rt_inline_hook(Cpu *c, u64 at);
int rt_code_patches_on(void);
int test_fixed_clock(u64 lr);   /* (hle_fight_test.c) */
void dragoon_wrapped_last(Cpu *c, u64 addr, GuestFn *orig);   /* (host.h) */
GuestFn hle_longjmp, hle__longjmp;
GuestFn hle_memcpy, hle_memmove, hle_memset, hle_memcmp, hle_memchr, hle_strlen, hle_strcmp, hle_strncmp, hle_strchr, hle_strcpy;
}

static dragoon_engine *engine;
static u32 ahead;   /* how many threads compile ahead */

#define AT(field) (int32_t)offsetof(Cpu, field)
static const dragoon_arm64_registers registers = {
    offsetof(Cpu, x), offsetof(Cpu, sp), offsetof(Cpu, v), offsetof(Cpu, flags), offsetof(Cpu, fpcr),
    offsetof(Cpu, fpsr), offsetof(Cpu, tpidr), offsetof(Cpu, tpidrro), offsetof(Cpu, exclusive), offsetof(Cpu, value)};

/* ---- the game's code --------------------------------------------------------------- */
/* Where the code ends in each 16 MB, or 0. Every module begins at such a boundary (host.c SLOT_SHIFT). */
#define PARTS 256
#define PART (DRAGOON_CODE_SIZE / PARTS)
static u64 code_end[PARTS];

static inline bool in_window(u64 pc) { return pc - DRAGOON_CODE < DRAGOON_CODE_SIZE; }

static bool is_code(u64 pc) {
    return in_window(pc) && !(pc & 3) && pc < __atomic_load_n(&code_end[(pc - DRAGOON_CODE) / PART], __ATOMIC_ACQUIRE);
}

static bool fetch(void *, u64 pc, u32 *word) {
    if (!is_code(pc)) return false;
    *word = ld32(pc);
    return true;
}

void dragoon_code(u64 start, u64 size) {
    if (!in_window(start) || !in_window(start + size) || start % PART) rt_fatal("code at %#llx, where Dragoon has none", (unsigned long long)start);
    for (u64 at = start; at < start + size; at += PART)
        __atomic_store_n(&code_end[(at - DRAGOON_CODE) / PART], start + size, __ATOMIC_RELEASE);
}

/* ---- compiling ahead --------------------------------------------------------------------- */
/* What an earlier run compiled, in order: <modules>/regions.bin. tools/dragoon.py removes it when the modules change. */
static u64 *known;
static size_t known_count;
static char known_path[1100];

static void read_known(const char *dir) {
    snprintf(known_path, sizeof known_path, "%s/regions.bin", dir);
    FILE *f = fopen(known_path, "rb");
    if (!f) return;
    fseek(f, 0, SEEK_END);
    long bytes = ftell(f);
    rewind(f);
    known = bytes > 0 ? (u64 *)malloc((size_t)bytes) : NULL;
    if (known) known_count = fread(known, sizeof *known, (size_t)bytes / sizeof *known, f);
    fclose(f);
}

static int by_address(const void *a, const void *b) {
    u64 x = *(const u64 *)a, y = *(const u64 *)b;
    return x < y ? -1 : x > y;
}

/* (at exit. Another file first, then its name: a game that is started again meanwhile reads all of it or none) */
static void write_known(void) {
    size_t room = dragoon_regions(engine, NULL, 0) + 4096, n;
    u64 *pcs = (u64 *)malloc((room + known_count) * sizeof *pcs);
    if (!pcs) return;
    n = dragoon_regions(engine, pcs, room);
    if (n > room) n = room;
    /* (a module that this run did not load keeps what was known of it) */
    for (size_t i = 0; i < known_count; i++) if (!is_code(known[i])) pcs[n++] = known[i];
    qsort(pcs, n, sizeof *pcs, by_address);
    char path[1200];
    snprintf(path, sizeof path, "%s.%d", known_path, (int)getpid());
    FILE *f = fopen(path, "wb");
    if (f) {
        bool good = fwrite(pcs, sizeof *pcs, n, f) == n;
        good &= !fclose(f);
        if (!good || rename(path, known_path)) remove(path);
    }
    free(pcs);
}

void dragoon_ahead(const RtModule *mod) {
    if (!ahead) return;
    size_t n = 0;
    u64 *pcs = (u64 *)malloc((known_count + mod->entry_count) * sizeof *pcs);
    if (!pcs) return;
    for (size_t i = 0; i < known_count; i++)
        if (known[i] - mod->base < mod->text_size && !rt_native_at(known[i])) pcs[n++] = known[i];
    for (u32 i = 0; i < mod->entry_count; i++)
        if (!rt_native_at(mod->base + mod->entries[i])) pcs[n++] = mod->base + mod->entries[i];
    dragoon_precompile(engine, pcs, n, NULL);
    free(pcs);
}

void dragoon_changed(u64 start, u64 size) { dragoon_invalidate(engine, start, size); }

/* ---- stubs ---------------------------------------------------------------------------- */
/* Host functions made as they are needed: `target(cpu, argument)`. */
#define STUB 32
#define STUBS (1u << 20)
static u8 *stubs_written, *stubs_run;
static u32 stub_count;

static GuestFn *stub(void (*target)(Cpu *, u64), u64 argument) {
    u32 i = __atomic_fetch_add(&stub_count, 1, __ATOMIC_RELAXED);
    if (i >= STUBS) rt_fatal("too many stubs for guest functions");
    u8 *p = stubs_written + (size_t)i * STUB;
    memset(p, 0xCC, STUB);
    p[0] = 0x48; p[1] = 0xBE; memcpy(p + 2, &argument, 8);   /* mov rsi, argument */
    p[10] = 0x48; p[11] = 0xB8; memcpy(p + 12, &target, 8);  /* mov rax, target */
    p[20] = 0xFF; p[21] = 0xE0;                              /* jmp rax */
    return (GuestFn *)(stubs_run + (size_t)i * STUB);
}

/* ---- running ---------------------------------------------------------------------------- */
static thread_local Cpu *current;   /* whose guest code this thread runs, or ran last */

#define GOES_ON 1   /* (in Cpu.called: with the original. No function is there) */

/* Whether the native function that has just come back ended with dragoon_last. */
static bool went_on(Cpu *c) { return __builtin_expect(c->called == GOES_ON, 0) ? (c->called = 0, true) : (c->called = 0, false); }

/* Where a run may end, compiled code calls this. It costs a few nanoseconds when it goes on. `patch`: other instructions
 * for the one that is there, or NULL. */
static u64 maybe_back(void *patch, void *state, u64 pc) {
    Cpu *c = (Cpu *)state;
    if (pc == c->back && c->sp == c->bottom) {
        c->stop = 1;   /* (looked at right after this) */
        return pc;
    }
    const RtPatch *p = (const RtPatch *)patch;
    if (!p) return DRAGOON_ORIGINAL;
    for (u32 i = 0; i < p->count; i++) {
        c->pc = pc;
        if (dragoon_arm64_interpret(&registers, c, &c->pc, p->words[i]).kind != DRAGOON_ARM64_DONE)
            rt_fatal("a code patch at %#llx has an instruction that it cannot have", (unsigned long long)pc);
    }
    return pc + 4;
}

/* A bit for each instruction: there is something that makes the engine look whether the run ends there. */
static u8 *held;
static u8 *inlined;   /* the same: rt_inline_hook is called before it */

static bool bit_at(const u8 *bits, u64 addr) {
    u64 i = (addr - DRAGOON_CODE) / 4;
    return __atomic_load_n(&bits[i >> 3], __ATOMIC_ACQUIRE) >> (i & 7) & 1;
}

static void set_bit_at(u8 *bits, u64 addr) {
    u64 i = (addr - DRAGOON_CODE) / 4;
    __atomic_fetch_or(&bits[i >> 3], (u8)(1 << (i & 7)), __ATOMIC_RELEASE);
}

static pthread_mutex_t hooks = PTHREAD_MUTEX_INITIALIZER;   /* (what `held` and `inlined` say is what the engine has) */

static void hold(u64 back) {
    if (!is_code(back)) return;   /* (0, as from rt_call: the engine always comes back for that) */
    if (bit_at(held, back)) return;
    pthread_mutex_lock(&hooks);
    if (!bit_at(held, back)) {
        if (!rt_native_at(back)) dragoon_hook_call(engine, back, maybe_back, NULL);   /* (else the engine stops there anyway) */
        set_bit_at(held, back);
    }
    pthread_mutex_unlock(&hooks);
}

void dragoon_inline(u64 addr) {
    if (!is_code(addr)) return;
    pthread_mutex_lock(&hooks);
    set_bit_at(inlined, addr);
    dragoon_hook_stop(engine, addr, 1);   /* (also instead of a leaf: only go_on calls rt_inline_hook) */
    if (!rt_native_at(addr)) set_bit_at(held, addr);
    pthread_mutex_unlock(&hooks);
}

void dragoon_patches(const RtModule *mod) {
    for (u32 i = 0; i < mod->patch_count; i++) {
        const RtPatch *p = &mod->patches[i];
        const u64 addr = mod->base + p->offset;
        if (p->switched && !rt_code_patches_on()) continue;
        if (p->count == 1) {
            st32(addr, p->words[0]);
            dragoon_changed(addr, 4);
        } else {
            pthread_mutex_lock(&hooks);
            dragoon_hook_call(engine, addr, maybe_back, (void *)p);
            set_bit_at(held, addr);
            pthread_mutex_unlock(&hooks);
        }
    }
}

/* Native functions that only look at memory and registers. Compiled code calls them without coming back here. */
#define LEAVES 32
static GuestFn *leaves[LEAVES] = {hle_memcpy, hle_memmove, hle_memset, hle_memcmp, hle_memchr, hle_strlen, hle_strcmp,
                                  hle_strncmp, hle_strchr, hle_strcpy, dragoon_tick};

static bool is_leaf(GuestFn *fn) {
    for (GuestFn *leaf : leaves) if (fn == leaf) return true;
    return false;
}

void dragoon_leaf(GuestFn *fn) {
    if (is_leaf(fn)) return;
    for (GuestFn *&leaf : leaves) if (!leaf) { leaf = fn; return; }
    rt_fatal("too many native functions that compiled code calls");
}

void dragoon_tick(Cpu *c) { c->x[0] = test_fixed_clock(c->x[30]) ? FIXED_TICK : rt_ticks(); }

static thread_local bool in_leaf;   /* (it must not run the guest: Dragoon's registers and stack are in use) */

static u64 call_leaf(void *fn, void *state, u64 pc) {
    Cpu *c = (Cpu *)state;
    u64 back = c->x[30];
    c->called = pc;
    in_leaf = true;
    ((GuestFn *)fn)(c);
    in_leaf = false;
    return went_on(c) ? DRAGOON_ORIGINAL : back;
}

void dragoon_watch(u64 addr, GuestFn *fn) {
    if (is_leaf(fn) && !(is_code(addr) && bit_at(inlined, addr))) dragoon_hook_call(engine, addr, call_leaf, (void *)fn);
    else dragoon_hook_stop(engine, addr, 1);
}

/* An instruction that Dragoon leaves to the emulator. */
static void system_instruction(Cpu *c, u64 pc) {
    u32 w = ld32(pc);
    dragoon_arm64_step s = dragoon_arm64_interpret(&registers, c, &c->pc, w);
    switch (s.kind) {
    case DRAGOON_ARM64_DONE: return;
    case DRAGOON_ARM64_SYSTEM: {
        u64 next = c->pc;
        rt_svc(c, s.number);
        current = c;
        c->pc = next;
        return;
    }
    case DRAGOON_ARM64_CHANGED: dragoon_changed(s.line, 64); return;
    case DRAGOON_ARM64_BREAK: rt_trap(c, pc, "exception-generating instruction");
    }
    if (w >> 20 == 0xD53) {   /* mrs: the processor is a Cortex-A57, as tools/lift.py has it */
        u64 v;
        switch (w >> 5 & 0x7FFF) {
        case 0x5F01: case 0x5F02: v = rt_ticks(); break;
        case 0x5F00: v = 19200000; break;
        case 0x5807: v = 4; break;
        case 0x5801: v = 0x8444C004; break;
        default: rt_trap(c, pc, "unknown system register");
        }
        if ((w & 31) != 31) c->x[w & 31] = v;
        c->pc = pc + 4;
        return;
    }
    char why[64];
    snprintf(why, sizeof why, w >> 16 == 0 || w == 0xE7FFDEFE ? "udf" : "unknown instruction %08x", w);
    rt_trap(c, pc, why);
}

static void go_on(Cpu *c, const u64 back, const u64 bottom, bool original) {
    for (;;) {
        if (original && bit_at(inlined, c->pc)) {
            rt_inline_hook(c, c->pc);   /* (guest code, which may do anything) */
            current = c;
        }
        dragoon_event e = original ? dragoon_run_original(engine, c) : dragoon_run(engine, c);
        original = false;
        const u64 pc = c->pc;
        if (pc == back && c->sp == bottom) return;
        if (e.kind == DRAGOON_STOPPED || e.kind == DRAGOON_DEADLINE) continue;
        if (e.kind == DRAGOON_INTERPRET && is_code(pc)) {
            system_instruction(c, pc);
            continue;
        }
        GuestFn *fn = rt_native_at(pc);
        if (!fn) {
            if (e.kind == DRAGOON_HOOK) { original = true; continue; }   /* (an inline hook, or what was here is gone) */
            fn = rt_lookup(pc);   /* (a new fighter's address range, or it says what is wrong) */
        }
        /* Two that never return. If the frame they go to is in this run, no host frame is in the way. */
        if (fn == rt_unwind_jumpto && ld64(c->x[0] + 0xF8) < bottom) { original = true; continue; }
        if (fn == hle_longjmp || fn == hle__longjmp)
            if (u64 to = rt_guest_longjmp(c, bottom)) { c->pc = to; continue; }
        const u64 next = c->x[30];
        c->called = pc;
        fn(c);
        current = c;   /* (another fiber may have run on this thread, or this one is on another thread now) */
        if (went_on(c)) {
            c->pc = pc;
            original = true;
            continue;
        }
        c->pc = next;
        if (next == back && c->sp == bottom) return;
    }
}

static void prepare(Cpu *c) {
    c->next = DRAGOON_NO_NEXT;
    c->exclusive = DRAGOON_ARM64_NOTHING;
    c->deadline = INT64_MAX;
    c->table = dragoon_table(engine);
}

static u32 deepest;   /* the most runs one inside another (dragoon_status: about right is enough) */

static void run(Cpu *c, u64 at, bool original) {
    if (__builtin_expect(in_leaf, 0)) rt_fatal("the native function at %#llx is a leaf (dragoon_leaf), but it runs the guest's code at %#llx", (unsigned long long)c->called, (unsigned long long)at);
    /* (a new fiber starts with its own entry as the return address: it is never left that way) */
    const u64 back = c->x[30] == at ? UINT64_MAX : c->x[30], bottom = c->sp, outer_back = c->back, outer_bottom = c->bottom;
    const u32 depth = c->depth + 1;
    if (!c->table) prepare(c);
    if (depth > __atomic_load_n(&deepest, __ATOMIC_RELAXED)) __atomic_store_n(&deepest, depth, __ATOMIC_RELAXED);
    hold(back);
    current = c;
    c->pc = at;
    for (;;) {
        c->back = back;
        c->bottom = bottom;
        c->depth = depth;
        c->called = 0;
        try {
            go_on(c, back, bottom, original);
            break;
        } catch (const RtEhSignal &e) {   /* (a longjmp or a guest's exception that passed native functions) */
            if (e.sp >= bottom) throw;
            current = c;
            c->pc = e.lp;
            original = false;
        }
    }
    c->back = outer_back;
    c->bottom = outer_bottom;
    c->depth = depth - 1;
}

static void enter(Cpu *c, u64 at) { run(c, at, false); }
static void enter_original(Cpu *c, u64 at) { run(c, at, true); }

static GuestFn **entered;   /* dragoon_enter's stub for each instruction that has one */

GuestFn *dragoon_enter(u64 addr) {
    if (!is_code(addr)) rt_fatal("indirect call to %#llx, which is not code", (unsigned long long)addr);
    GuestFn **at = &entered[(addr - DRAGOON_CODE) / 4], *fn = __atomic_load_n(at, __ATOMIC_ACQUIRE);
    if (fn) return fn;
    fn = stub(enter, addr);
    GuestFn *none = NULL;
    return __atomic_compare_exchange_n(at, &none, fn, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE) ? fn : none;
}

GuestFn *dragoon_original(u64 addr) { return stub(enter_original, addr); }

void dragoon_last(Cpu *c, GuestFn *orig) {
    const u8 *p = (const u8 *)orig;
    if (p - stubs_run >= 0 && p - stubs_run < (ptrdiff_t)STUBS * STUB && c->called) {
        u64 at;
        void (*target)(Cpu *, u64);
        memcpy(&at, p + 2, 8);
        memcpy(&target, p + 12, 8);
        if (target == enter_original && at == c->called) {
            c->called = GOES_ON;
            return;
        }
    }
    orig(c);
}

void dragoon_wrapped_last(Cpu *c, u64 addr, GuestFn *orig) {
    if (c->called == addr) c->called = GOES_ON;
    else orig(c);
}

GuestFn *dragoon_wrapper(void (*wrap)(Cpu *, GuestFn *), GuestFn *orig) {
    return stub((void (*)(Cpu *, u64))(void *)wrap, (u64)(uintptr_t)orig);
}

/* ---- reports ------------------------------------------------------------------------------ */
/* (also from a signal handler, and with a stack that is not one: takes no lock and does not fault) */
static bool read_pair(u64 at, u64 out[2]) {
    struct iovec to = {out, 16}, from = {RT_HOST(at), 16};
    return !(at & 7) && process_vm_readv(getpid(), &to, 1, &from, 1, 0) == 16;
}

int dragoon_frames(u64 *pcs, int max) {
    const Cpu *c = current;
    if (!c || max < 2) return 0;
    int n = 0;
    pcs[n++] = c->pc;
    if (is_code(c->x[30]) && c->x[30] != c->pc) pcs[n++] = c->x[30];
    for (u64 fp = c->x[29], frame[2]; n < max && read_pair(fp, frame); fp = frame[0]) {
        if (is_code(frame[1]) && frame[1] != pcs[n - 1]) pcs[n++] = frame[1];
        if (frame[0] <= fp) break;
    }
    return n;
}

u64 dragoon_guest_of(u64 host) {
    u64 pc = engine ? dragoon_whose(engine, (const void *)(uintptr_t)host) : UINT64_MAX;
    return pc == UINT64_MAX ? 0 : pc;
}

void dragoon_status(void) {
    const dragoon_stats s = dragoon_get_stats(engine);
    fprintf(stderr, "[dragoon] %llu regions from %llu instructions, %llu KB of code and %llu KB of tables, %llu ms of compiling "
            "(longest %llu us), %llu changed, %llu flushes, %llu waiting; entered %llu times, "
            "at most %u deep, %u stubs\n",
            (unsigned long long)s.regions, (unsigned long long)s.instructions, (unsigned long long)s.code >> 10,
            (unsigned long long)s.tables >> 10, (unsigned long long)s.nanoseconds / 1000000, (unsigned long long)s.longest / 1000,
            (unsigned long long)s.changed, (unsigned long long)s.flushes, (unsigned long long)s.waiting, (unsigned long long)s.entered,
            __atomic_load_n(&deepest, __ATOMIC_RELAXED), __atomic_load_n(&stub_count, __ATOMIC_RELAXED));
}

static void end_once(void) {
    if (getenv("SSBU_DRAGOON_STATUS")) dragoon_status();   /* (it is part of SSBU_STATUS' reports, too) */
    if (ahead) write_known();
}

/* (two threads may end the program at once: the second waits, or the first one's file would not be finished) */
void dragoon_end(void) {
    static pthread_once_t once = PTHREAD_ONCE_INIT;
    if (engine) pthread_once(&once, end_once);
}

static void *reserve(size_t bytes) {
    void *p = mmap(NULL, bytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (p == MAP_FAILED) rt_fatal("no address space for Dragoon's tables");
    return p;
}

/* (on a thread of its own, whose lower priority the engine's threads get from it) */
static void *start_engine(void *options) {
    setpriority(PRIO_PROCESS, (id_t)gettid(), 10);
    rt_cores_any();
    return dragoon_arm64_new((const dragoon_options *)options, &registers, DRAGOON_CODE);
}

static int flush_ms;

/* (for tests: no code may count on staying where it is. With less time than the code of one exception takes to compile, 15 ms or
 * so, the game hardly gets on) */
static void *flush_again(void *none) {
    for (;;) {
        usleep((useconds_t)flush_ms * 1000);
        dragoon_flush(engine);
    }
    return none;
}

void dragoon_start(const char *dir) {
    if (!__builtin_cpu_supports("x86-64-v3")) rt_fatal("Dragoon needs a processor with AVX2. The recompiled game doesn't (--no-dragoon)");
    held = (u8 *)reserve(DRAGOON_CODE_SIZE / 4 / 8);
    inlined = (u8 *)reserve(DRAGOON_CODE_SIZE / 4 / 8);
    entered = (GuestFn **)reserve(DRAGOON_CODE_SIZE / 4 * sizeof *entered);
    int fd = memfd_create("guest function stubs", MFD_CLOEXEC);
    size_t bytes = (size_t)STUBS * STUB;
    if (fd >= 0 && !ftruncate(fd, (off_t)bytes)) {
        stubs_written = (u8 *)mmap(NULL, bytes, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        stubs_run = (u8 *)mmap(NULL, bytes, PROT_READ | PROT_EXEC, MAP_SHARED, fd, 0);
    }
    if (!stubs_written || stubs_written == MAP_FAILED || stubs_run == MAP_FAILED) rt_fatal("no executable memory");
    close(fd);

    const char *threads = getenv("SSBU_DRAGOON_AHEAD");   /* 0: everything is compiled when it is first run */
    long cores = sysconf(_SC_NPROCESSORS_ONLN);
    ahead = threads ? (u32)atoi(threads) : cores < 4 ? 1 : cores < 24 ? (u32)cores / 2 : 12;
    if (ahead > 64) ahead = 64;
    const char *mb = getenv("SSBU_DRAGOON_MB");   /* for machine code: everything is compiled anew when it is full */
    u64 size = mb && atoi(mb) > 0 ? (u64)atoi(mb) : 1536;
    if (size < 4 * (ahead + 1)) size = 4 * (ahead + 1);   /* (4 MB for each thread that compiles) */
    dragoon_options options = {};
    options.layout = {AT(cycles), AT(deadline), AT(pc), AT(next), AT(stop), AT(table), 0, AT(calls)};
    options.fetch = fetch;
    options.memory = (size < 2047 ? size : 2047) << 20;
    options.threads = ahead;
    pthread_t starts;
    void *made = NULL;
    if (!pthread_create(&starts, NULL, start_engine, &options)) pthread_join(starts, &made);
    engine = (dragoon_engine *)made;
    if (!engine) rt_fatal("Dragoon did not start");
    read_known(dir);
    atexit(dragoon_end);
    const char *flush = getenv("SSBU_DRAGOON_FLUSH_MS");
    flush_ms = flush ? atoi(flush) : 0;
    if (flush_ms > 0) pthread_create(&starts, NULL, flush_again, NULL);
}
