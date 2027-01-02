/* Offline checks of the native kernel's three guest cores (runtime/kernel.c), with no game: guest threads that wait inside a
 * native function, as a plugin's hook does that reads a file.
 *
 *   Linux:   clang -O1 -idirafter runtime/macos/include -I runtime/linux/include -I runtime tools/dev/schedtest.c runtime/linux/win32.c -lpthread -o build/schedtest
 *   Windows and macOS: as tests/test_kernel_cores.py builds it
 *
 *   schedtest order     Two threads of one core. The first waits; the second wakes it, then waits for what only the first does
 *                       after its wait. The first has to go on from its wait, not from its slice's start, and while the second waits.
 *   schedtest stress    Threads of all cores wake each other, change each other's priority and cores, and sleep inside native
 *                       functions, while rollback's holds stop the cores, and save and load the kernel's state.
 *
 * Exit code 0 when every check passes. */
#include <stdarg.h>
#include "../../runtime/kernel.c"
#include "../../runtime/clock.h"

/* ---- what kernel.c needs from the rest of the runtime ---------------------------------- */
int rt_trace;
void rb_shadow_note(u64 at, u64 size) { (void)at; (void)size; }
void rb_thread_record(void *kthread) { (void)kthread; }
void *rb_thread_ended(void) { return 0; }
volatile LONG rb_vi_point;
void rb_wait_point(Cpu *c) { (void)c; }
void skyline_note_sleep(unsigned long long ns) { (void)ns; }
int movie_preroll_skip(u64 ns) { (void)ns; return 0; }
u64 rt_clock_ns(void) { return clock_now_ns(); }
void rt_call(Cpu *c, u64 guest_addr) { (void)c; (void)guest_addr; }
const char *rt_describe(u64 guest_addr, char *buf, size_t n) { snprintf(buf, n, "%#llx", (unsigned long long)guest_addr); return buf; }
void rt_backtrace_thread(HANDLE thread, int max_frames) { (void)thread; (void)max_frames; }
static void over(int code) { fflush(stdout); _exit(code); }   /* (the cores never end) */
_Noreturn void rt_fatal(const char *fmt, ...) {
    va_list a;
    va_start(a, fmt); printf("FATAL: "); vprintf(fmt, a); printf("\n"); va_end(a);
    over(3);
    for (;;) {}
}
u64 rt_callsym(Cpu *c, const char *symbol, int n, ...) { (void)c; (void)symbol; (void)n; return 0; }
void *ipc_connect(const char *port) { (void)port; return NULL; }
u32 ipc_request(Cpu *c, void *session, u64 message, u64 size) { (void)c; (void)session; (void)message; (void)size; return 0; }
void ipc_close(void *session) { (void)session; }
void gpu_memory_unmapping(u64 addr, u64 size) { (void)addr; (void)size; }
u8 *rt_marks;
int rt_marks_wanted(void) { return 0; }
void rb_marks_away(u64 at, u64 size) { (void)at; (void)size; }
void rt_thread_hint_latency(int timer_thread) { (void)timer_thread; }
void rt_cores_game(void) {}
void one_cache_pin_thread(void) {}
void perf_session_clean_exit(void) {}
void dragoon_retry_call(Cpu *c) { (void)c; rt_fatal("a retry, where every wait is inside a native function"); }
#ifdef __APPLE__
void rt_upnp_remove(void) {}
#endif

/* ---- the guest's threads --------------------------------------------------------------- */
#define STRESS 24
static volatile LONG in_slice[STRESS + 1], ended, woken_in_time;
static u32 event[STRESS + 1];
static int rounds = 400;

/* (what hle_fs.c's read_at does until its bytes are there) */
static void wait_past(Cpu *c, u32 handle, u64 seq, u64 deadline) {
    while (kernel_event_seq(handle) == seq && !kernel_yield_timed_out(c)) kernel_yield_retry_seq(c, handle, seq, deadline);
    kernel_yield_clear(c);
}

static volatile u64 second_waits;
static void first(Cpu *c) {
    u64 seq = kernel_event_seq(event[0]);
    c->x[20] = 1;
    wait_past(c, event[0], seq, ~0ull);
    woken_in_time = second_waits != 0;
    kernel_signal_event(event[1]);
}
static void second(Cpu *c) {
    u64 seq = kernel_event_seq(event[1]);
    kernel_signal_event(event[0]);
    second_waits = 1;
    wait_past(c, event[1], seq, ~0ull);
}

static void stress(Cpu *c) {
    u32 me = (u32)c->x[0], r = me * 2654435761u + 1;
    for (int i = 0; i < rounds; i++) {
        r = r * 1664525u + 1013904223u;
        kernel_signal_event(event[(r >> 8) % STRESS]);
        if (r >> 24 & 1) {   /* (another thread's priority or cores change, whatever it is doing: a mutex's owner gets its waiters' priority) */
            KThread *other = threads[(r >> 16) % nthreads];
            u64 x[3] = {c->x[0], c->x[1], c->x[2]};
            c->x[0] = other->handle; c->x[1] = 28 + (r >> 4) % 20;
            if (r >> 25 & 1) rt_svc(c, 0x0D);   /* SetThreadPriority */
            else { c->x[1] = (r >> 4) % 3; c->x[2] = 1ull << c->x[1] | (r >> 6 & 7); rt_svc(c, 0x0F); }   /* SetThreadCoreMask */
            if ((u32)c->x[0]) rt_fatal("thread %u: a change of another thread failed: %#x", me, (u32)c->x[0]);
            memcpy(c->x, x, sizeof x);
        }
        if (r >> 30) { u64 seq = kernel_event_seq(event[me]); wait_past(c, event[me], seq, now_ns() + 50000 + (r >> 12) % 300000); }
        else { u64 x0 = c->x[0]; c->x[0] = (r >> 12) % 100000; rt_svc(c, 0x0B); c->x[0] = x0; }   /* (SleepThread) */
        if (tls_kthread != c->thread || rt_thread_cpu != c || cores[tls_core->id].current != c->thread) rt_fatal("thread %u goes on as another one", me);
    }
}

/* A slice of guest code that calls a native function, which waits. */
int dragoon_run_slice(Cpu *c, u64 back, u64 bottom) {
    (void)back; (void)bottom;
    u32 me = (u32)c->x[0];
    if (InterlockedIncrement(&in_slice[me]) != 1) rt_fatal("thread %u was started again while its first slice waits", me);
    c->depth += 2;
    ((void (*)(Cpu *))(uintptr_t)c->pc)(c);
    c->depth -= 2;
    InterlockedIncrement(&ended);
    return 1;
}

static void start(void (*fn)(Cpu *), u32 me, i32 priority, i32 core) {
    EnterCriticalSection(&klock);
    KThread *t = new_thread((u64)(uintptr_t)fn, me, 0, priority, core);
    t->started = 1;
    sched_make_ready(t);
    LeaveCriticalSection(&klock);
}

static void (*main_does)(Cpu *);
static void first_then_second(Cpu *c) { (void)c; start(first, 1, 44, 2); start(second, 2, 44, 2); }
static void all_stress(Cpu *c) { (void)c; for (u32 i = 1; i < STRESS; i++) start(stress, i, 28 + i % 20, i % 4 ? (i32)(i % 3) : -1); }

static DWORD WINAPI the_cores(LPVOID p) { (void)p; kernel_start_cores(); return 0; }

int main(int argc, char **argv) {
    int all = argc > 1 && !strcmp(argv[1], "stress");
    setvbuf(stdout, NULL, _IONBF, 0);
    kernel_init();
    for (u32 i = 0; i <= STRESS; i++) event[i] = kernel_create_event();
    u32 handle;
    Cpu *c = kernel_main_thread(&handle);
    main_does = all ? all_stress : first_then_second;
    c->pc = (u64)(uintptr_t)main_does;
    LONG want = all ? STRESS : 3;
    CloseHandle(CreateThread(NULL, 0, the_cores, NULL, 0, NULL));
    u64 end = now_ns() + (all ? 40 : 5) * 1000000000ull;
    u32 holds = 0, loads = 0;
    while (ended < want) {
        if (now_ns() > end) { printf("FAIL: %d of %d threads ended; the others wait for good\n", (int)ended, (int)want); kernel_dump_threads(); over(1); }
        Sleep(1);
        if (!all || ended < 1) continue;
        if (!kernel_rb_hold_cores(2000)) { printf("FAIL: the cores did not stop for a save\n"); kernel_dump_threads(); over(1); }
        holds++;
        void *state = kernel_rb_save();
        const char *why = state ? kernel_rb_check(state) : "no state";
        if (why) { printf("FAIL: %s\n", why); over(1); }
        kernel_rb_load(state);
        kernel_rb_free(state);
        loads++;
        kernel_rb_release_cores();
    }
    if (!all && !woken_in_time) { printf("FAIL: the first thread went on before the second waited\n"); over(1); }
    if (all && holds < 20) { printf("FAIL: only %u holds\n", holds); over(1); }
    printf("ok: %d threads ended, %u holds, %u loads\n", (int)ended, holds, loads);
    over(0);
    return 0;
}
