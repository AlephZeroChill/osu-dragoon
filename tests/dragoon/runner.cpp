/* runtime/dragoon.cpp by itself, with a few guest functions: native functions that go on with the game's own code
 * (dragoon_last, dragoon_wrapped_last), those that compiled code calls directly (dragoon_leaf), and a plugin whose functions
 * return flags. tests/test_dragoon.py builds and runs it. Arguments: a folder for its files, and `refused` for a leaf that
 * runs the guest's code, which must end the program, or `marked` for the marks of what the guest writes (runtime/rt_marks.h). */
#include "dragoon.cpp"
#include <stdarg.h>

static int failed;
#define CHECK(x) do { if (!(x)) { failed++; printf("line %d: %s\n", __LINE__, #x); } } while (0)

/* ---- the runtime's part ---------------------------------------------------------------- */
static struct { u64 addr; GuestFn *fn; } natives[8];
static void replace(u64 addr, GuestFn *fn) {   /* (NULL: the game's own code again) */
    int i = 0;
    while (natives[i].addr && natives[i].addr != addr) i++;
    natives[i] = {addr, fn};
}
static int inline_hooks, marked, passed;
extern "C" {
int kernel_rb_switch(void) { return marked; }
void kernel_rb_passed(void *) { passed++; }
_Noreturn void rt_fatal(const char *fmt, ...) {
    va_list a;
    va_start(a, fmt);
    vprintf(fmt, a);
    va_end(a);
    printf("\n");
    fflush(stdout);
    _Exit(7);
}
GuestFn *rt_native_at(u64 addr) {
    for (int i = 0; i < 8; i++) if (natives[i].addr == addr) return natives[i].fn;
    return NULL;
}
GuestFn *rt_lookup(u64 addr) { GuestFn *fn = rt_native_at(addr); return fn ? fn : dragoon_enter(addr); }
void rt_inline_hook(Cpu *, u64) { inline_hooks++; }
int rt_code_patches_on(void) { return 0; }
void rt_svc(Cpu *, u32 n) { rt_fatal("svc %u", n); }
void rt_trap(Cpu *, u64 pc, const char *why) { rt_fatal("%s at %#llx", why, (unsigned long long)pc); }
u64 rt_guest_longjmp(Cpu *, u64) { return 0; }
void rt_unwind_jumpto(Cpu *) {}
u64 rt_ticks(void) { return 12345; }
#ifndef _WIN32
void rt_cores_any(void) {}
#endif
void one_cache_any(void) {}
int test_fixed_clock(u64 lr) { return lr == 1; }
#define NONE(name) void name(Cpu *) { rt_fatal(#name); }
NONE(hle_longjmp) NONE(hle__longjmp) NONE(hle_memcpy) NONE(hle_memmove) NONE(hle_memset) NONE(hle_memcmp) NONE(hle_memchr)
NONE(hle_strlen) NONE(hle_strcmp) NONE(hle_strncmp) NONE(hle_strchr) NONE(hle_strcpy)
NONE(hle__ZN2nn3hid15GetNpadStyleSetERKj)
NONE(hle__ZN2nn3hid19GetTouchScreenStateILm16EEEvPNS0_16TouchScreenStateIXT_EEE)
NONE(hle__ZN2nn3hid21GetSixAxisSensorStateEPNS0_18SixAxisSensorStateERKNS0_19SixAxisSensorHandleE)
NONE(hle__ZN2nn2pl8IsVrModeEv)
}

/* ---- the guest's ------------------------------------------------------------------------- */
#define LOOP DRAGOON_CODE
#define FIRST (LOOP + 0x100)
#define SECOND (LOOP + 0x200)
#define PLUGIN (LOOP + PART)
static u32 bl(u64 from, u64 to) { return 0x94000000 | ((u32)(to - from) / 4 & 0x3FFFFFF); }

static void guest(void) {
    if (VirtualAlloc((void *)LOOP, 0x1000, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE) != (void *)LOOP) rt_fatal("no memory for the code");
    const u32 loop[] = {
        0xA9BF7BFD,                /* stp x29, x30, [sp, #-16]! */
        bl(LOOP + 4, FIRST),
        bl(LOOP + 8, SECOND),
        0xF1000673,                /* subs x19, x19, #1 */
        0x54FFFFA1,                /* b.ne LOOP + 4 */
        0xA8C17BFD,                /* ldp x29, x30, [sp], #16 */
        0xD65F03C0};
    const u32 first[] = {0x91000400, 0xD65F03C0}, second[] = {0x91000421, 0xD65F03C0};   /* add x0, x0, #1 (or x1, x1), ret */
    memcpy((void *)LOOP, loop, sizeof loop);
    memcpy((void *)FIRST, first, sizeof first);
    memcpy((void *)SECOND, second, sizeof second);
    dragoon_code(LOOP, 0x1000, 0);

    if (VirtualAlloc((void *)PLUGIN, 0x1000, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE) != (void *)PLUGIN) rt_fatal("no memory for the plugin");
    const u32 plugin_code[] = {
        0xA9BF7BFD,                /* stp x29, x30, [sp, #-16]! */
        0xD63F0060,                /* blr x3 (not bl: that function would be compiled as part of this one) */
        0x1A9F17E0,                /* cset w0, eq */
        0xA8C17BFD,                /* ldp x29, x30, [sp], #16 */
        0xD65F03C0};
    const u32 compares[] = {0xEB02003F, 0xD65F03C0};   /* cmp x1, x2, ret */
    memcpy((void *)PLUGIN, plugin_code, sizeof plugin_code);
    memcpy((void *)(PLUGIN + 0x100), compares, sizeof compares);
    dragoon_code(PLUGIN, 0x1000, 1);
}

static void native(u64 at, GuestFn *fn) {
    replace(at, fn);
    dragoon_watch(at, fn);
}

static Cpu cpu;
static u64 own_stack[512], *stack = own_stack;
/* Runs the loop that often. How many times it entered compiled code. */
static u64 loop(u64 times) {
    memset(cpu.x, 0, sizeof cpu.x);
    cpu.sp = (u64)(uintptr_t)(stack + 500);
    cpu.x[19] = times;
    const u64 before = dragoon_get_stats(engine).entered;
    rt_lookup(LOOP)(&cpu);
    CHECK(cpu.sp == (u64)(uintptr_t)(stack + 500) && !cpu.x[19] && !cpu.depth && !cpu.called);
    return dragoon_get_stats(engine).entered - before;
}

static GuestFn *first_own, *second_own;
static int wrapped_own_called;
static void only_looks(Cpu *c) { c->x[2]++; dragoon_last(c, first_own); }
/* Every fourth time it does the function's work itself. */
static void sometimes(Cpu *c) {
    if (++c->x[2] % 4 == 0) { c->x[0] += 100; return; }
    dragoon_last(c, first_own);
}
static void not_the_last(Cpu *c) { second_own(c); c->x[1] += 10; }
static void calls_and_goes_on(Cpu *c) {
    second_own(c);
    dragoon_last(c, second_own);   /* (after a run inside this one: that is over, and this has to go on all the same) */
}
static void another_ones(Cpu *c) { dragoon_last(c, first_own); }   /* (in place of the second function) */
static void wrapped_own(Cpu *c) { wrapped_own_called++; first_own(c); }
static void wrapped(Cpu *c) { c->x[2]++; dragoon_wrapped_last(c, FIRST, wrapped_own); }
static void runs_the_guest(Cpu *c) { first_own(c); }

int main(int argc, char **argv) {
    if (argc < 2) return 2;
    marked = argc > 2 && !strcmp(argv[2], "marked");
    dragoon_start(argv[1]);
    guest();
    first_own = dragoon_original(FIRST);
    second_own = dragoon_original(SECOND);
    const u64 N = 1000;

    /* The loop puts two registers on the stack, here the last ones of a block of memory that a mark stands for. */
    CHECK((rt_marks != NULL) == marked);
    if (marked) {
        const u64 at = RT_MARKED + 0x10000;
        u8 *mark = rt_marks + ((at - RT_MARKED) >> RT_MARK_SHIFT);
        CHECK(VirtualAlloc((void *)at, 0x10000, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE) == (void *)at);
        CHECK(VirtualAlloc(rt_marks, 0x1000, MEM_COMMIT, PAGE_READWRITE) == rt_marks);
        stack = (u64 *)(at + 8 * RT_MARK_BLOCK) - 500;
        passed = 0;
        CHECK(loop(N) < 20 && cpu.x[0] == N && passed);
        for (int i = 0; i < 16; i++) CHECK(mark[i] == (i == 7));
        printf("%d failed\n", failed);
        fflush(stdout);
        _Exit(failed != 0);
    }

    CHECK(loop(N) < 20);
    CHECK(cpu.x[0] == N && cpu.x[1] == N);

    /* A plugin's function that compares, and its caller that looks at the result. */
    for (u64 other = 4; other < 7; other++) {
        cpu.x[1] = 5;
        cpu.x[2] = other;
        cpu.x[3] = PLUGIN + 0x100;
        rt_lookup(PLUGIN)(&cpu);
        CHECK(cpu.x[0] == (other == 5));
    }

    if (argc > 2 && !strcmp(argv[2], "refused")) {
        dragoon_leaf(runs_the_guest);
        native(FIRST, runs_the_guest);
        loop(1);
        return 0;   /* (it must not get here) */
    }

    /* Not a leaf: compiled code is left for each call, but it goes on in the same run. */
    native(FIRST, only_looks);
    CHECK(loop(N) >= N);
    CHECK(cpu.x[0] == N && cpu.x[1] == N && cpu.x[2] == N);

    /* As a leaf, no more. */
    dragoon_leaf(sometimes);
    dragoon_leaf(sometimes);
    native(FIRST, sometimes);
    CHECK(loop(N) < 20);
    CHECK(cpu.x[0] == N / 4 * 3 + N / 4 * 100 && cpu.x[1] == N && cpu.x[2] == N);

    /* Beside one that goes on afterwards, that runs the function twice, or that has another function's code run. */
    native(SECOND, not_the_last);
    loop(N);
    CHECK(cpu.x[0] == N / 4 * 3 + N / 4 * 100 && cpu.x[1] == 11 * N);
    native(SECOND, calls_and_goes_on);
    loop(N);
    CHECK(cpu.x[1] == 2 * N && cpu.x[2] == N);
    replace(FIRST, NULL);
    dragoon_unhook(engine, FIRST);
    native(SECOND, another_ones);
    loop(N);
    CHECK(cpu.x[0] == 2 * N && cpu.x[1] == 0);
    replace(SECOND, NULL);
    dragoon_unhook(engine, SECOND);

    /* A wrapper of a function at a fixed address: the game's own code runs without a call of `wrapped_own`. */
    dragoon_leaf(wrapped);
    native(FIRST, wrapped);
    CHECK(loop(N) < 20);
    CHECK(cpu.x[0] == N && cpu.x[2] == N && !wrapped_own_called);
    cpu.x[0] = 0;
    cpu.x[30] = 0;
    wrapped(&cpu);   /* (from the runtime, where nobody would go on) */
    CHECK(cpu.x[0] == 1 && wrapped_own_called == 1);

    /* An inline hook before the instruction where a leaf is: both have their turn. */
    dragoon_inline(FIRST);
    loop(N);
    CHECK(cpu.x[0] == N && cpu.x[2] == N && inline_hooks == (int)N);
    native(FIRST, wrapped);   /* (and it stays so) */
    loop(N);
    CHECK(cpu.x[2] == N && inline_hooks == 2 * (int)N);

    /* The clock, which is one of the leaves from the start. */
    native(SECOND, dragoon_tick);
    replace(FIRST, NULL);
    CHECK(is_leaf(dragoon_tick));
    cpu.x[30] = 1;
    dragoon_tick(&cpu);
    CHECK(cpu.x[0] == FIXED_TICK);
    cpu.x[30] = 2;
    dragoon_tick(&cpu);
    CHECK(cpu.x[0] == 12345);

    printf("%d failed\n", failed);
    fflush(stdout);
    _Exit(failed != 0);
}
