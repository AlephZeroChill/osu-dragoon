// The made-up game: what a game does with the console's system, checked, and some work whose time is printed.
#include "game.h"
#include <string.h>
#include <atomic>
#include <map>
#include <stdexcept>
#include <string>
#include <vector>

extern "C" {
extern void (*const init_start[])(void) __attribute__((visibility("hidden")));
extern void (*const init_end[])(void) __attribute__((visibility("hidden")));
__attribute__((visibility("hidden"))) void module_init(void) { for (auto *f = init_start; f < init_end; f++) (*f)(); }
extern int subsdk_calls;
int subsdk_sum(int a, int b);
void subsdk_throw(int x);
void nninitStartup(void);
void nnMain(void);
extern const u8 nro_start[], nro_end[];
extern u64 extra_module;
}

static int constructed;
__attribute__((constructor(200))) static void first() { constructed = subsdk_calls; }
__attribute__((constructor(300))) static void second() {
    try {
        subsdk_throw(constructed + 2);
    } catch (int x) {
        constructed = x;
    }
}

#define CALL __attribute__((noinline))

// ---- exceptions --------------------------------------------------------------------------------------------------------------
static int destroyed;
struct Guard { int x; ~Guard() { destroyed += x; } };
CALL static double deep(int n, double x) {
    Guard g{n};
    if (!n) return subsdk_throw(int(x)), x;
    return deep(n - 1, x * 1.5) + g.x;
}
CALL static int exceptions() {
    int sum = 0;
    for (int i = 0; i < 200; i++) {
        double kept = i * 0.25;   // (in a register that calls keep: the unwinder has to bring it back)
        try {
            sum += int(deep(i % 9, i + 1));
        } catch (int x) {
            sum += x + int(kept);
        }
    }
    try {
        try {
            std::vector<int> v(3);
            v.at(5) = 1;
        } catch (const std::logic_error &e) {
            sum += int(strlen(e.what()));
            throw std::runtime_error("again");
        }
    } catch (const std::exception &e) {
        say("exceptions: %d, %d guards, last: %s", sum, destroyed, e.what());
    }
    return sum;
}

// ---- jumps -------------------------------------------------------------------------------------------------------------------------
CALL static void down(u64 *buffer, int n, volatile double *x) {
    *x = *x + n * 0.5;
    if (!n) guest_longjmp(buffer, 3);
    down(buffer, n - 1, x);
    *x = 0;
}
CALL static void jumps() {
    u64 buffer[JUMP_BUFFER];
    volatile int times = 0;
    volatile double x = 0;
    const int r = guest_setjmp(buffer);
    if (times < 5) {
        times = times + 1;
        CHECK(r == (times == 1 ? 0 : 3));
        down(buffer, times * 3, &x);
    }
    say("jumps: %d, %.1f", int(times), double(x));
    // A buffer whose frame is gone and used again.
    int sum = 0;
    for (volatile int i = 0; i < 1000; i = i + 1) {
        if (!guest_setjmp(buffer)) down(buffer, i & 3, &x);
        else sum += i;
    }
    CHECK(sum == 499500);
}

// ---- threads -----------------------------------------------------------------------------------------------------------------------
static std::atomic<u32> counted, wide_counted[2];
static u32 locked_count, lock_word;
static u32 waiting_key, items, taken;
static u32 my_tag() {
    u64 region;
    asm("mrs %0, tpidrro_el0" : "=r"(region));
    return *reinterpret_cast<u32 *>(region + 0x110);
}
static void lock(u32 *word) {
    const u32 tag = my_tag();
    for (;;) {
        u32 was = 0;
        if (__atomic_compare_exchange_n(word, &was, tag, false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) return;
        if ((was & ~0x40000000u) == tag) return;
        if (!(was & 0x40000000u) && !__atomic_compare_exchange_n(word, &was, was | 0x40000000u, false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) continue;
        svc_lock(was & ~0x40000000u, word, tag);
    }
}
static void unlock(u32 *word) {
    u32 tag = my_tag();
    if (!__atomic_compare_exchange_n(word, &tag, 0, false, __ATOMIC_RELEASE, __ATOMIC_RELAXED)) svc_unlock(word);
}
static void worker(void *p) {
    const u64 me = reinterpret_cast<u64>(p);
    for (int i = 0; i < 20000; i++) {
        counted.fetch_add(1, std::memory_order_relaxed);
        if (!(i & 7)) {
            lock(&lock_word);
            locked_count++;
            unlock(&lock_word);
        }
    }
    int caught = 0;
    for (int i = 0; i < 100; i++) {
        try {
            deep(i & 7, double(me + 1));
        } catch (int x) {
            caught += x;
        }
    }
    wide_counted[0] += caught;
    lock(&lock_word);
    while (taken < 400) {
        while (!items && taken < 400) {
            svc_wait_key(&lock_word, &waiting_key, my_tag(), 1000000);
            lock(&lock_word);   // (it returns with the word ours, or after the time without it)
        }
        if (items) items--, taken++;
    }
    unlock(&lock_word);
    svc_signal_key(&waiting_key, -1);
}
CALL static void threads() {
    u32 handles[4];
    destroyed = 0;
    for (u64 i = 0; i < 4; i++) handles[i] = thread_make(worker, reinterpret_cast<void *>(i), 0x10000);
    for (int i = 0; i < 400; i++) {
        lock(&lock_word);
        items++;
        unlock(&lock_word);
        svc_signal_key(&waiting_key, 1);
        if (!(i & 63)) svc_sleep(50000);
    }
    for (u32 h : handles) {
        u32 index = 9;
        CHECK(!svc_wait(&index, &h, 1, ~0ull));
        CHECK(!index);
    }
    say("threads: %u counted, %u behind the lock, %u caught, %u taken", counted.load(), locked_count, wide_counted[0].load(), taken);
}

// ---- fibers -------------------------------------------------------------------------------------------------------------------------
static Fiber main_fiber;
static u64 handed;
struct Script { Fiber fiber; int id; bool over; };
static void script_entry(void *p) {
    Script *s = static_cast<Script *>(p);
    double kept = s->id;
    for (int i = 0; i < 3 + s->id % 3; i++) {
        kept = kept * 1.25 + i;
        try {
            if (i == 1) deep(3, s->id + 1);
        } catch (int x) {
            kept += x;
        }
        handed += u64(kept * 100);
        fiber_switch(&s->fiber, &main_fiber);
    }
    s->over = true;
    for (;;) fiber_switch(&s->fiber, &main_fiber);
}
extern "C" void finalize_fiber(Fiber *f);
CALL static void fibers() {
    constexpr u64 STACK = 0x4000;
    const u64 start = svc_ticks();
    int switches = 0;
    for (int round = 0; round < 40; round++) {
        std::vector<Script> scripts(10);
        std::vector<void *> stacks;
        for (int i = 0; i < 10; i++) {
            scripts[i].id = round * 10 + i;
            stacks.push_back(::operator new(STACK));
            fiber_make(&scripts[i].fiber, script_entry, &scripts[i], stacks[i], STACK);
        }
        for (int left = 10; left;) {
            left = 0;
            for (Script &s : scripts)
                if (!s.over) fiber_switch(&main_fiber, &s.fiber), left++, switches++;
        }
        for (Script &s : scripts) {
            finalize_fiber(&s.fiber);
            CHECK(s.fiber.finalized == 1);
        }
        for (void *s : stacks) ::operator delete(s);
    }
    // An exception that passes the runtime's own function around finalize_fiber.
    try {
        Guard g{1};
        Fiber f = {};
        f.finalized = ~0ull;
        finalize_fiber(&f);
        CHECK(!"no exception");
    } catch (int x) {
        CHECK(x == 55);
    }
    took("fibers", svc_ticks() - start);
    say("fibers: %d switches, %llu", switches, (unsigned long long)handed);
}

// ---- the C++ library, numbers as text, memory ---------------------------------------------------------------------------
CALL static void library() {
    std::map<std::string, int> words;
    const char *text = "the quick brown fox jumps over the lazy dog and the other quick dog sleeps";
    for (const char *p = text; *p;) {
        const char *end = strchr(p, ' ');
        if (!end) end = p + strlen(p);
        words[std::string(p, end)]++;
        p = *end ? end + 1 : end;
    }
    std::string all;
    for (auto &[word, count] : words) all += word + "=" + std::to_string(count) + " ";
    say("library: %s", all.c_str());
    say("numbers: %.17g %.3f %e %g %d %x %lld", 1.0 / 3, 2.0 / 3, 1.5e300 * 7, 1e-320, -5, 0xbeef, -(1ll << 62));
    std::vector<u8> a(5000), b(5000);
    u32 sum = 0;
    for (u32 i = 0; i < 5000; i++) a[i] = u8(i * 31 ^ i >> 4);
    for (u32 n = 0; n < 300; n++) {
        memcpy(&b[n * 7 % 97], &a[n * 5 % 89], n * 13 % 1000);
        memmove(&b[n % 50], &b[n % 40 + 3], n * 11 % 700);
        memset(&b[n * 3], int(n), n % 33);
        const void *c = memchr(&b[n], 77, 1000);
        sum = sum * 31 + b[n * 11 % 5000] + (c ? u32(static_cast<const u8 *>(c) - &b[n]) : 5) + (memcmp(&a[n], &b[n], 100) < 0);
    }
    say("memory: %08x", sum);
}

// ---- a module loaded while the game runs -----------------------------------------------------------------------------------
namespace nn::ro {
struct Module { u64 object; u32 state, pad; u64 more[16]; };
u32 LoadModule(Module *module, const void *image, void *buffer, unsigned long size, int flag);
u32 LookupModuleSymbol(unsigned long *address, const Module *module, const char *name);
}
CALL static void module() {
    const u64 size = nro_end - nro_start;
    u8 *image = static_cast<u8 *>(::operator new(size + 0x1000));
    image = reinterpret_cast<u8 *>((reinterpret_cast<u64>(image) + 0xFFF) & ~0xFFFull);
    memcpy(image, nro_start, size);
    static nn::ro::Module m;
    CHECK(!nn::ro::LoadModule(&m, image, ::operator new(0x10000), 0x10000, 1));
    unsigned long at = 0;
    CHECK(!nn::ro::LookupModuleSymbol(&at, &m, "nro_run"));
    auto run = reinterpret_cast<int (*)(int (*)(int), int)>(at);
    extra_module = m.object;
    int sum = 0;
    for (int i = 0; i < 50; i++) sum += run([](int x) { return x * 3 + subsdk_sum(x, 1); }, i);
    try {
        run([](int x) -> int { throw x + 1000; }, 5);
        CHECK(!"no exception");
    } catch (int x) {
        sum += x;
    }
    say("module: %d", sum);
}

// ---- code that changes ------------------------------------------------------------------------------------------------------
extern "C" {
int patched_one(void), patched_more(int), written(void), inlined(int);
extern const char inlined_at[];
// The runtime's own, for mods.
void A64HookFunction(void *target, void *replace, void **original);
void A64InlineHook(const void *at, void (*call)(u64 *registers));
void sky_memcpy(void *to, const void *from, u64 size);
}
CALL static int hooked(int x) { return x * 2 + subsdk_sum(x, 1); }
static int (*hooked_original)(int);
static int replaces(int x) { return hooked_original(x + 1) + 1000; }
CALL static void changes() {
    say("patches: %d %d", patched_one(), patched_more(11));
    int before = 0, after = 0;
    for (int i = 0; i < 20; i++) before += hooked(i) + inlined(i) + written();
    A64HookFunction(reinterpret_cast<void *>(hooked), reinterpret_cast<void *>(replaces), reinterpret_cast<void **>(&hooked_original));
    A64InlineHook(inlined_at, [](u64 *x) { x[0] += subsdk_sum(3, 4); });
    const u32 word = 0x52800D20;   // (mov w0, #105)
    sky_memcpy(reinterpret_cast<void *>(written), &word, 4);
    for (int i = 0; i < 20; i++) after += hooked(i) + inlined(i) + written();
    say("mods: %d %d", before, after);
    CHECK(before == 20 * 5 + 590 + 9 * 65536 + 2 * 210);
}

// ---- work with its time -------------------------------------------------------------------------------------------------------------
CALL static void work() {
    static const char *const names[] = {"crc", "copy", "lz", "sort", "matrix", "list", "display", "script", "skin", "bounce", "mix"};
    for (int i = 0; kernel_table[i]; i++) {
        u32 sum = kernel_table[i]();   // (once so that everything is compiled)
        const u64 start = svc_ticks();
        for (int k = 0; k < 20; k++) sum = sum * 31 + kernel_table[i]();   // (some go on from what they left)
        took(names[i], svc_ticks() - start);
        say("%s: %08x", names[i], sum);
    }
}

void nninitStartup(void) { say("start-up: %d constructed, %d from subsdk0", constructed, subsdk_sum(20, 22)); }

void nnMain(void) {
    CHECK(subsdk_calls == 41);
    exceptions();
    jumps();
    library();
    threads();
    fibers();
    module();
    changes();
    work();
    run_lua();
    say("all done");
}
