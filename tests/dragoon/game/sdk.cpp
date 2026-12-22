// The made-up sdk: start-up, a small C library around musl's, and what LLVM's unwinder and C++ library need.
#include "game.h"
#include <link.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <atomic>
#include <new>

namespace {

// ---- memory: a bump allocator with lists of freed blocks by size, behind the guest's own mutex -------------------------
struct Mutex {
    u32 word = 0;
    static u32 me() {
        u64 region;
        asm("mrs %0, tpidrro_el0" : "=r"(region));
        return *reinterpret_cast<u32 *>(region + 0x110);   // (its handle: start() and thread_entry put it there)
    }
    void lock() {
        const u32 tag = me();
        for (;;) {
            u32 none = 0;
            if (__atomic_compare_exchange_n(&word, &none, tag, false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) return;
            if ((none & ~0x40000000u) == tag) return;   // (handed over by unlock)
            if (!(none & 0x40000000u) && !__atomic_compare_exchange_n(&word, &none, none | 0x40000000u, false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) continue;
            svc_lock(none & ~0x40000000u, &word, tag);
        }
    }
    void unlock() {
        u32 tag = me();
        if (!__atomic_compare_exchange_n(&word, &tag, 0, false, __ATOMIC_RELEASE, __ATOMIC_RELAXED)) svc_unlock(&word);
    }
};

Mutex memory_lock;
u8 *heap, *heap_end;
struct Free { Free *next; };
Free *freed[40];

struct alignas(16) Block { u64 kind, bytes; };

void *allocate(u64 bytes) {
    u64 kind = bytes <= 16 ? 4 : 64 - __builtin_clzll(bytes - 1);
    memory_lock.lock();
    Block *b;
    if (freed[kind]) {
        b = reinterpret_cast<Block *>(freed[kind]) - 1;
        freed[kind] = freed[kind]->next;
    } else {
        b = reinterpret_cast<Block *>(heap);
        heap += sizeof *b + (u64(1) << kind);
        CHECK(heap <= heap_end);
    }
    memory_lock.unlock();
    *b = {kind, bytes};
    return b + 1;
}

u8 thread_pointers[16][512];   // (musl's thread structure lies below what tpidr_el0 points to)
std::atomic<u32> threads;

void own_thread(u32 handle) {
    u64 region;
    asm("mrs %0, tpidrro_el0" : "=r"(region));
    *reinterpret_cast<u32 *>(region + 0x110) = handle;
    asm("msr tpidr_el0, %0" : : "r"(thread_pointers[threads++] + 256));
}

} // namespace

extern "C" {

void *malloc(size_t n) { return allocate(n); }
void free(void *p) {
    if (!p) return;
    Block *b = static_cast<Block *>(p) - 1;
    memory_lock.lock();
    Free *f = static_cast<Free *>(p);
    f->next = freed[b->kind];
    freed[b->kind] = f;
    memory_lock.unlock();
}
void *calloc(size_t n, size_t size) { void *p = malloc(n * size); return memset(p, 0, n * size); }
void *realloc(void *p, size_t n) {
    if (!p) return malloc(n);
    Block *b = static_cast<Block *>(p) - 1;
    if (n <= u64(1) << b->kind) { b->bytes = n; return p; }
    void *q = malloc(n);
    memcpy(q, p, b->bytes);
    free(p);
    return q;
}
void *aligned_alloc(size_t align, size_t n) { CHECK(align <= 16); return malloc(n); }
int posix_memalign(void **p, size_t align, size_t n) { *p = aligned_alloc(align, n); return 0; }

void say(const char *format, ...) {
    char text[400];
    va_list ap;
    va_start(ap, format);
    int n = vsnprintf(text, sizeof text, format, ap);
    va_end(ap);
    svc_print(text, n < int(sizeof text) ? n : sizeof text - 1);
}
void took(const char *what, u64 ticks) { say("time %s %llu us", what, (unsigned long long)(ticks * 10 / 192)); }
void fail(const char *file, int line, const char *what) {
    say("FAILED: %s:%d: %s", file, line, what);
    svc_break(1, line, 0);
    svc_exit_process();
}
void abort(void) { fail("sdk", 0, "abort"); }

// ---- threads and fibers ---------------------------------------------------------------------------------------------------
struct Start { void (*entry)(void *); void *argument; std::atomic<u32> handle; };
static void thread_entry(void *p) {
    Start s = {static_cast<Start *>(p)->entry, static_cast<Start *>(p)->argument, {static_cast<Start *>(p)->handle.load()}};
    own_thread(s.handle);
    free(p);
    s.entry(s.argument);
    svc_exit_thread();
}
u32 thread_make(void (*entry)(void *), void *argument, u64 stack) {
    Start *s = new (malloc(sizeof *s)) Start{entry, argument, {}};
    u32 handle = 0;
    u8 *bottom = static_cast<u8 *>(malloc(stack));
    CHECK(!svc_create_thread(&handle, thread_entry, s, bottom + (stack & ~u64(15)), 44, -2));
    s->handle = handle;
    CHECK(!svc_start_thread(handle));
    return handle;
}

void throw_int(int x) { throw x; }
void _ZN2nn2os6detail20DispatchFiberContextEPPNS1_22FiberContextForHorizonES4_(void **save, void **load);
static void fiber_entry(void *);
struct Frame { u64 x0, x19to30[12], pad, q8to15[16]; };
static_assert(sizeof(Frame) == 0xF0);
extern "C" void fiber_start();
asm(".text\n.type fiber_start, %function\nfiber_start:\n.cfi_startproc\n.cfi_undefined x30\nblr x19\nbrk #1\n.cfi_endproc\n.size fiber_start, .-fiber_start\n");
void fiber_make(Fiber *f, void (*entry)(void *), void *argument, void *stack, u64 size) {
    Frame *frame = reinterpret_cast<Frame *>(static_cast<u8 *>(stack) + (size & ~u64(15))) - 1;
    memset(frame, 0, sizeof *frame);
    frame->x0 = reinterpret_cast<u64>(argument);
    frame->x19to30[0] = reinterpret_cast<u64>(entry);
    frame->x19to30[11] = reinterpret_cast<u64>(fiber_start);
    memset(f, 0, sizeof *f);
    f->context = frame;
}
void fiber_switch(Fiber *from, Fiber *to) {
    _ZN2nn2os6detail20DispatchFiberContextEPPNS1_22FiberContextForHorizonES4_(&from->context, &to->context);
}

// ---- for LLVM's libraries, which were built for glibc ----------------------------------------------------------------------
int __vfprintf_chk(FILE *, int, const char *format, va_list ap) {
    char text[300];
    int n = vsnprintf(text, sizeof text, format, ap);
    svc_print(text, n < int(sizeof text) ? n : sizeof text - 1);
    return n;
}
int __vsnprintf_chk(char *to, size_t n, int, size_t, const char *format, va_list ap) { return vsnprintf(to, n, format, ap); }
void *__memcpy_chk(void *to, const void *from, size_t n, size_t) { return memcpy(to, from, n); }
int fflush(FILE *) { return 0; }
long syscall(long, ...) { return -1; }
unsigned long getauxval(unsigned long) { return 0; }
void *dlsym(void *, const char *) { return nullptr; }
int dladdr(const void *, void *) { return 0; }
char *getenv(const char *) { return nullptr; }
long time(long *) { return 1000000000; }
u64 __stack_chk_guard = 0x1234567887654321;
void __stack_chk_fail(void) { fail("sdk", 0, "a stack was overwritten"); }
int pthread_rwlock_rdlock(pthread_rwlock_t *) { return 0; }
int pthread_rwlock_wrlock(pthread_rwlock_t *) { return 0; }
int pthread_rwlock_unlock(pthread_rwlock_t *) { return 0; }
int pthread_mutex_lock(pthread_mutex_t *) { return 0; }
int pthread_mutex_unlock(pthread_mutex_t *) { return 0; }
int pthread_cond_wait(pthread_cond_t *, pthread_mutex_t *) { return 0; }
int pthread_cond_broadcast(pthread_cond_t *) { return 0; }
int __cxa_thread_atexit_impl(void (*)(void *), void *, void *) { return 0; }
int __cxa_atexit(void (*)(void *), void *, void *) { return 0; }
void *__dso_handle = nullptr;
void __cxa_pure_virtual() { fail("sdk", 0, "pure virtual"); }

struct Globals { void *caught; u32 uncaught; };
Globals *__cxa_get_globals_fast() {   // (each thread's, in its thread-local region, which a fiber takes along: as libc++abi has them)
    u64 region;
    asm("mrs %0, tpidrro_el0" : "=r"(region));
    return reinterpret_cast<Globals *>(region + 0x120);
}
Globals *__cxa_get_globals() { return __cxa_get_globals_fast(); }

// Where the unwinder finds the modules' tables. The runtime loads them at these addresses.
u64 extra_module;   // (an NRO)
int dl_iterate_phdr(int (*call)(dl_phdr_info *, size_t, void *), void *data) {
    const u64 bases[] = {0x7100000000, 0x7108000000, 0x7109000000, extra_module};
    for (u64 base : bases) {
        if (!base) continue;
        const int *mod = reinterpret_cast<const int *>(base + *reinterpret_cast<const u32 *>(base + 4));
        const u64 at = reinterpret_cast<u64>(mod) - base;
        ElfW(Phdr) parts[2] = {};
        parts[0].p_type = PT_LOAD;
        parts[0].p_memsz = at;   // (all code lies before the header)
        parts[1].p_type = PT_GNU_EH_FRAME;
        parts[1].p_vaddr = at + mod[4];
        parts[1].p_memsz = mod[5] - mod[4];
        dl_phdr_info info = {};
        info.dlpi_addr = base;
        info.dlpi_name = "module";
        info.dlpi_phdr = parts;
        info.dlpi_phnum = 2;
        if (int r = call(&info, sizeof info, data)) return r;
    }
    return 0;
}

// ---- start-up ------------------------------------------------------------------------------------------------------------------
extern void (*const init_start[])(void) __attribute__((visibility("hidden")));
extern void (*const init_end[])(void) __attribute__((visibility("hidden")));
__attribute__((visibility("hidden"))) void module_init(void) { for (auto *f = init_start; f < init_end; f++) (*f)(); }

void nninitInitializeSdkModule(void);
void nninitStartup(void);
void nnMain(void);
static bool memory_ready;
} // extern "C"

namespace nn {
namespace ro {
struct Module { u64 object; };
u32 LookupModuleSymbol(unsigned long *address, const Module *module, const char *name) {
    const u64 base = module->object, mod = base + *reinterpret_cast<const u32 *>(base + 4);
    u64 tables[8] = {};
    for (auto *d = reinterpret_cast<const u64 *>(mod + *reinterpret_cast<const int *>(mod + 4)); d[0]; d += 2)
        if (d[0] < 8) tables[d[0]] = base + d[1];
    const u32 count = reinterpret_cast<const u32 *>(tables[DT_HASH])[1];
    const ElfW(Sym) *symbols = reinterpret_cast<const ElfW(Sym) *>(tables[DT_SYMTAB]);
    for (u32 i = 0; i < count; i++) {
        if (!symbols[i].st_shndx || strcmp(reinterpret_cast<const char *>(tables[DT_STRTAB]) + symbols[i].st_name, name)) continue;
        *address = base + symbols[i].st_value;
        return 0;
    }
    return 0xA16;
}
}
namespace os {
u64 *leave;   // (where to jump from here, past the runtime's own function)
void InitializeVirtualAddressMemory() {
    memory_ready = true;
    if (leave) guest_longjmp(leave, 7);
}
}
namespace init {
void Start(unsigned long handle, unsigned long, void (*ready)(), void (*initializers)()) {
    own_thread(u32(handle));
    u64 at;
    CHECK(!svc_set_heap_size(&at, 0x10000000));
    heap = reinterpret_cast<u8 *>(at);
    heap_end = heap + 0x10000000;
    say("the sdk starts");
    ready();
    nninitInitializeSdkModule();
    CHECK(memory_ready);
    initializers();
    u64 buffer[JUMP_BUFFER];
    static int jumped;   // (often: nothing of the native function may stay on the host's stack)
    if (int x = guest_setjmp(buffer)) jumped += x;
    if (jumped < 7 * 1000) {
        os::leave = buffer;
        nninitInitializeSdkModule();
        CHECK(!"no jump");
    }
    os::leave = nullptr;
    say("jumped past a native function: %d", jumped);
    nninitStartup();
    nnMain();
    svc_exit_process();
}
}
}
