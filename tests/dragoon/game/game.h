// What the made-up game's modules share. The sdk has the functions, as on the console.
#pragma once
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef uint8_t u8;
typedef uint32_t u32;
typedef uint64_t u64;

// System calls.
u32 svc_set_heap_size(u64 *address, u64 size);
u32 svc_create_thread(u32 *handle, void (*entry)(void *), void *argument, void *stack_top, int priority, int core);
u32 svc_start_thread(u32 handle);
void svc_exit_thread(void) __attribute__((noreturn));
void svc_exit_process(void) __attribute__((noreturn));
void svc_sleep(u64 nanoseconds);
u32 svc_wait(u32 *index, const u32 *handles, int count, u64 timeout);
u32 svc_lock(u32 owner, u32 *address, u32 tag);
u32 svc_unlock(u32 *address);
u32 svc_wait_key(u32 *address, u32 *key, u32 tag, u64 timeout);
void svc_signal_key(u32 *key, int count);
u64 svc_ticks(void);
void svc_break(u32 why, u64 a, u64 b);
void svc_print(const char *text, u64 length);

// Prints a line. Everything in it must be the same in every run.
void say(const char *format, ...) __attribute__((format(printf, 1, 2)));
// Prints a line that may differ: how long something took.
void took(const char *what, u64 ticks);
void fail(const char *file, int line, const char *what) __attribute__((noreturn));
#define CHECK(x) ((x) ? (void)0 : fail(__FILE_NAME__, __LINE__, #x))

u32 thread_make(void (*entry)(void *), void *argument, u64 stack);

// The sdk's fibers, with the console's layout.
typedef struct Fiber { u8 before[0x50]; void *context; u64 finalized; } Fiber;
void fiber_make(Fiber *f, void (*entry)(void *), void *argument, void *stack, u64 size);
void fiber_switch(Fiber *from, Fiber *to);

// As the C library has them.
int guest_setjmp(void *buffer) __asm__("setjmp") __attribute__((returns_twice));
void guest_longjmp(void *buffer, int value) __asm__("longjmp") __attribute__((noreturn));
#define JUMP_BUFFER 64   // u64s

typedef u32 Kernel(void);
extern Kernel *const kernel_table[];
void run_lua(void);

#ifdef __cplusplus
}
#endif
