/* What was written to guest memory since the last savestate (hle_rb_state.c): one byte for each block of it, set by every write.
 * There are two kinds, never both in one program:
 *   with Dragoon (SSBU_DRAGOON) its code sets them (dragoon_marks in dragoon.h), and hle_rb_marked.h saves and loads by them;
 *   in a recompiled game (SSBU_STORE_MARKS) the compiled stores do, and hle_rb_marks.h and hle_rb_look.h go by them.
 * What is native and writes guest memory goes through here for both. P and G2H (host.h) give pointers that can only be read, so
 * that the compiler (and tests/dragoon/guest_writes.py) finds what forgets to; PW and G2W give one to write, and mark. */
#pragma once
#include "recomp.h"

#ifdef SSBU_DRAGOON   /* (rt_marks is NULL without rollback) */
#define RT_MARKED       0x6000000000ull   /* all memory the guest writes to: from the alias area to the address space's end */
#define RT_MARKED_SIZE  0x2000000000ull
#ifndef RT_MARK_SHIFT
#define RT_MARK_SHIFT   8
#endif
#define RT_MARK_BLOCK   (1u << RT_MARK_SHIFT)
/* A mark also says that this many bytes behind its block may have been written. Only Dragoon's marks need that. */
#ifndef RT_MARK_BEYOND
#define RT_MARK_BEYOND  128u
#endif
extern u8 *rt_marks;
int rt_marks_wanted(void);   /* (dragoon.cpp) whether there will be any */
int rb_marks_fault(const void *address);   /* (hle_rb_marked.h) on a fault: whether it was the first mark of a megabyte. It can be set now */
void rb_marks_away(u64 at, u64 size);      /* (likewise) before the kernel takes memory from the guest, or gives it some */

/* Guest memory [addr, addr + bytes) was written. For a thread that a save does not wait for (the GPU's, the sound's) and for
 * a system call that a save may come in between: after the write. The others can say it before (rt_writing). */
static inline void rt_wrote(u64 addr, u64 bytes) {
    const u64 at = addr - RT_MARKED;
    if (!rt_marks || at >= RT_MARKED_SIZE || !bytes) return;
    u64 first = at >> RT_MARK_SHIFT, last = (at + bytes - 1) >> RT_MARK_SHIFT;
    if (last >= RT_MARKED_SIZE >> RT_MARK_SHIFT) last = (RT_MARKED_SIZE >> RT_MARK_SHIFT) - 1;
    for (; first <= last; first++) __atomic_store_n(&rt_marks[first], 1, __ATOMIC_RELEASE);
}
/* (the recompiled game's: nothing here writes without a mark) */
static inline void rt_holding(u64 addr, u64 bytes) { (void)addr; (void)bytes; }
static inline void rt_marks_refuse(const char *why, const char *what) { (void)why; (void)what; }
#elif defined SSBU_STORE_MARKS   /* (recomp.h has the table's place and what a mark covers) */
/* Store marks: what was written to guest memory since the last savestate (hle_rb_state.c). One byte for each 256-byte block,
 * set to 1 by every write: the compiled game's own (recomp.h's stores, tools/occ*), and through here
 * whatever native writes guest memory. P and G2H (host.h) give pointers that can only be read, so that the compiler finds what
 * forgets to; PW and G2W give one to write, and mark.
 *
 * The idea, the block's size, what a mark covers and the names PW, G2W, G2V, rt_wrote and rt_writing are AlephZeroChill's, from osu-dragoon
 * (runtime/rt_marks.h, GPL-3.0), as are most of the places in the runtime that use them.
 *
 * A mark at address m stands for the bytes m .. m + RT_MARK_REACH, past its block's end too: so one mark at the lowest address is
 * enough for stores close together, and for one across two blocks. Compiled code sets it after its stores, before any call. Stores
 * at SP plus a constant set none: a stack's pages are compared whole. */
#if !defined(_WIN32) && !defined(__linux__) && !defined(__APPLE__)
#error "SSBU_STORE_MARKS is for Windows, Linux and macOS only: nothing here makes the marks' table (host.c marks_reserve)"
#endif
#define RT_MARK_BLOCK       (1u << RT_MARK_SHIFT)
#define RT_MARK_TABLE       (uintptr_t)RT_MARK_OF(RT_MARK_LOW)
#define RT_MARK_TABLE_BYTES (RT_MARK_BYTES >> RT_MARK_SHIFT)
extern int rt_marks_on;                    /* the table is there, and the game's library marks its stores (host.c) */
/* (host.c) From here on, and until the game is closed, rollback does not go by the marks: something is about to write guest memory
 * that sets none, such as a mod's own library with plain pointers. Said before its first write; at any time, in a fight too: the next
 * save or load compares every open page whole, as without marks. why: a string that stays. */
extern const char *volatile rt_marks_refused;   /* why, or NULL */
void rt_marks_refuse(const char *why, const char *what);
/* Guest memory [addr, addr + bytes) was written: after the write. For a thread that a save does not wait for (the GPU's, the
 * sound's) and for a system call a save may come in between. Others may say it before (rt_writing). */
static inline void rt_wrote(u64 addr, u64 bytes) {
    if (!rt_marks_on || !bytes || addr - RT_MARK_LOW >= RT_MARK_BYTES || bytes > RT_MARK_LOW + RT_MARK_BYTES - addr) return;
    u8 *m = RT_MARK_OF(addr), *last = RT_MARK_OF(addr + bytes - 1);
    __atomic_thread_fence(__ATOMIC_RELEASE);
    do __atomic_store_n(m, 1, __ATOMIC_RELEASE); while (++m <= last);
}
/* The blocks said to be written before they are, since the last save (by the block's number, its low 16 bits): hle_rb_look.h leaves
 * their marks alone. */
extern u8 rt_held[1u << 16];
extern volatile int rt_held_any;
static inline void rt_holding(u64 addr, u64 bytes) {
    if (!rt_marks_on || !bytes) return;
    u64 b = addr >> RT_MARK_SHIFT, n = ((addr + bytes - 1) >> RT_MARK_SHIFT) - b + 1;
    if (n > sizeof rt_held) n = sizeof rt_held;
    for (; n; n--, b++) __atomic_store_n(&rt_held[(u16)b], 1, __ATOMIC_RELAXED);
    __atomic_store_n(&rt_held_any, 1, __ATOMIC_RELAXED);
}
void rb_look_start(void);                  /* (hle_rb_look.h) */
void rb_look_end(void);
static inline int rt_marks_wanted(void) { return 0; }
#else
static inline void rt_wrote(u64 addr, u64 bytes) { (void)addr; (void)bytes; }
static inline void rt_holding(u64 addr, u64 bytes) { (void)addr; (void)bytes; }
static inline void rt_marks_refuse(const char *why, const char *what) { (void)why; (void)what; }
static inline int rt_marks_wanted(void) { return 0; }
#endif

/* Guest memory that the caller writes to now, before it waits for anything or calls guest code. */
static inline void *rt_writing(u64 addr, u64 bytes) { rt_holding(addr, bytes); rt_wrote(addr, bytes); return RT_HOST(addr); }

#ifdef SSBU_DRAGOON
/* recomp.h's stores, for native code. (Generated code has those as they are.) */
#define RT_NOTED(T, N) \
    static inline void rt_st##N(u64 a, T v) { st##N(a, v); rt_wrote(a, sizeof v); } \
    static inline void rt_sta##N(u64 a, T v) { sta##N(a, v); rt_wrote(a, sizeof v); } \
    static inline u32 rt_cas##N(u64 a, u64 expect, u64 val) { u32 r = cas##N(a, expect, val); rt_wrote(a, sizeof(T)); return r; }
RT_NOTED(u8, 8) RT_NOTED(u16, 16) RT_NOTED(u32, 32) RT_NOTED(u64, 64)
static inline u32 rt_cas128(u64 a, u64 expect_lo, u64 expect_hi, u64 lo, u64 hi) { u32 r = cas128(a, expect_lo, expect_hi, lo, hi); rt_wrote(a, 16); return r; }
static inline void rt_zva_(u64 a) { rt_zva(a); rt_wrote(a & ~63ull, 64); }
static inline void rt_stv(Cpu *c, int n, u64 a, u64 bytes) { memcpy(rt_writing(a, bytes), &c->v[n], bytes); }
#define st8  rt_st8
#define st16 rt_st16
#define st32 rt_st32
#define st64 rt_st64
#define sta8  rt_sta8
#define sta16 rt_sta16
#define sta32 rt_sta32
#define sta64 rt_sta64
#define cas8  rt_cas8
#define cas16 rt_cas16
#define cas32 rt_cas32
#define cas64 rt_cas64
#define cas128 rt_cas128
#define rt_zva rt_zva_
#define stv8(c, n, a)   rt_stv(c, n, a, 1)
#define stv16(c, n, a)  rt_stv(c, n, a, 2)
#define stv32(c, n, a)  rt_stv(c, n, a, 4)
#define stv64(c, n, a)  rt_stv(c, n, a, 8)
#define stv128(c, n, a) rt_stv(c, n, a, 16)
#endif
