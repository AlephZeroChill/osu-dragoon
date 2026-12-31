/* What was written to guest memory since the last savestate (hle_rb_state.c): one byte for each block of it, set by every write.
 * There are two kinds, never both in one program:
 *   with Dragoon (SSBU_DRAGOON) its code sets them (dragoon_marks in dragoon.h), and hle_rb_marked.h saves and loads by them;
 *   in a recompiled game (SSBU_STORE_MARKS) the compiled stores do, and hle_rb_marks.h and hle_rb_look.h go by them.
 * What is native and writes guest memory goes through here for both. P and G2H (host.h) give pointers that can only be read, so
 * that the compiler (and tests/dragoon/guest_writes.py) finds what forgets to; PW and G2W give one to write, and mark. */
#pragma once
#include "recomp.h"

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
static inline void rt_holding(u64 addr, u64 bytes) { (void)addr; (void)bytes; }
static inline void rt_marks_refuse(const char *why, const char *what) { (void)why; (void)what; }

/* Guest memory that the caller writes to now, before it waits for anything or calls guest code. */
static inline void *rt_writing(u64 addr, u64 bytes) { rt_holding(addr, bytes); rt_wrote(addr, bytes); return RT_HOST(addr); }

/* recomp.h's stores, for native code. (Generated code has those as they are.)
 * Mark before writing so a lazy copy-on-first-mark shadow fault observes pre-write guest bytes,
 * and after writing so async threads (GPU/audio/net) remain marked if a save takes marks mid-store. */
#define RT_NOTED(T, N) \
    static inline void rt_st##N(u64 a, T v) { rt_wrote(a, sizeof v); st##N(a, v); rt_wrote(a, sizeof v); } \
    static inline void rt_sta##N(u64 a, T v) { rt_wrote(a, sizeof v); sta##N(a, v); rt_wrote(a, sizeof v); } \
    static inline u32 rt_cas##N(u64 a, u64 expect, u64 val) { rt_wrote(a, sizeof(T)); u32 r = cas##N(a, expect, val); rt_wrote(a, sizeof(T)); return r; }
RT_NOTED(u8, 8) RT_NOTED(u16, 16) RT_NOTED(u32, 32) RT_NOTED(u64, 64)
static inline u32 rt_cas128(u64 a, u64 expect_lo, u64 expect_hi, u64 lo, u64 hi) { rt_wrote(a, 16); u32 r = cas128(a, expect_lo, expect_hi, lo, hi); rt_wrote(a, 16); return r; }
static inline void rt_zva_(u64 a) { rt_wrote(a & ~63ull, 64); rt_zva(a); rt_wrote(a & ~63ull, 64); }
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
