/* Guest code, run by Dragoon (runtime/dragoon_run.h, docs/DRAGOON.md).
 *
 * Only guest code runs inside of dragoon_run. When it comes to a native function, dragoon_run returns, and the function is
 * called from here. So a native function may do what it always could: call guest code (which is another run, deeper on the host's
 * stack), switch fibers, wait, or never come back.
 *
 * A run ends when the guest is back at the address that x30 had, with the stack pointer it had. This is a real address of the
 * game's code if a wrapper calls the original (HLE_WRAP): the game's unwinder must find it on the stack. */
#define _CRT_SECURE_NO_WARNINGS
#include <dragoon.h>
#include <windows.h>   /* (on Linux linux/include/windows.h) */
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifndef _WIN32
#if defined(__x86_64__)
#include <cpuid.h>
#endif
#ifdef __linux__
#include <malloc.h>
#endif
#include <sys/resource.h>
#include <sys/uio.h>
#include <unistd.h>
#include "linux/cores.h"
#endif

extern "C" {
#include "host.h"
}
#include "dragoon_run.h"
#include "fight_test.h"
#include "one_cache.h"
#undef ExitProcess   /* (dragoon_exit.h: this is where it is called) */

/* Non-code sentinel address inside the 4 GiB Dragoon window for return-trampoline post-hooks (dragoon_hook_after). */
#define DRAGOON_HOOK_RETURN (DRAGOON_CODE + DRAGOON_CODE_SIZE - 4ull)

extern "C" {
void rt_unwind_jumpto(Cpu *c);
void rt_inline_hook(Cpu *c, u64 at);
int rt_code_patches_on(void);
int kernel_rb_switch(void);   /* (kernel.c) */
int test_fixed_clock(u64 lr);   /* (hle_fight_test.c) */
GuestFn hle_memcpy, hle_memmove, hle_memset, hle_memcmp, hle_memchr, hle_strlen, hle_strcmp, hle_strncmp, hle_strchr, hle_strcpy;
GuestFn hle__ZN2nn3hid15GetNpadStyleSetERKj, hle__ZN2nn3hid19GetTouchScreenStateILm16EEEvPNS0_16TouchScreenStateIXT_EEE,
    hle__ZN2nn3hid21GetSixAxisSensorStateEPNS0_18SixAxisSensorStateERKNS0_19SixAxisSensorHandleE, hle__ZN2nn2pl8IsVrModeEv;
}

static dragoon_engine *engine;
static u32 ahead;   /* how many threads compile ahead */

#define AT(field) (int32_t)offsetof(Cpu, field)
static const dragoon_arm64_registers registers = {
    offsetof(Cpu, x), offsetof(Cpu, sp), offsetof(Cpu, v), offsetof(Cpu, flags), offsetof(Cpu, fpcr),
    offsetof(Cpu, fpsr), offsetof(Cpu, tpidr), offsetof(Cpu, tpidrro), offsetof(Cpu, exclusive), offsetof(Cpu, value)};

/* Address space for a table of which little is used. table_part gives a part of it memory, zeroed the first time. (Linux does
 * that by itself, but Windows counts all that could be touched.) */
static u8 *table_space(size_t bytes) {
    u8 *p = (u8 *)VirtualAlloc(NULL, bytes, MEM_RESERVE, PAGE_READWRITE);
    if (!p) rt_fatal("no address space for Dragoon's tables");
    return p;
}

static void table_part(u8 *part, size_t bytes) {
    if (!VirtualAlloc(part, bytes, MEM_COMMIT, PAGE_READWRITE)) rt_fatal("no memory for Dragoon's tables");
}

/* ---- what was written -------------------------------------------------------------- */
static dragoon_marks marks_of;
static const dragoon_marks *marks;   /* NULL: nothing is noted */
u8 *rt_marks;

int rt_marks_wanted(void) {
    const char *e = getenv("SSBU_RB_MARKS");
    return kernel_rb_switch() && !(e && *e == '0');
}

/* The table: for every address the guest can write to, but most of it never used: it gets memory where it is touched
 * (rb_marks_fault). Compiled code has its address in its instructions, so it lies in the lower 2 GiB. */
static void marks_start(void) {
    if (!rt_marks_wanted()) return;
    const u64 bytes = RT_MARKED_SIZE >> RT_MARK_SHIFT;
    u64 at = 0x10000000;
    while (at + bytes <= 0x7fff0000 && !VirtualAlloc((void *)at, bytes, MEM_RESERVE, PAGE_READWRITE)) at += 0x1000000;
    if (at + bytes > 0x7fff0000) rt_fatal("no room for the savestates' marks below 2 GB");
    rt_marks = (u8 *)at;
    marks_of.table = (int32_t)((i64)at - (i64)(RT_MARKED >> RT_MARK_SHIFT));
    marks_of.shift = RT_MARK_SHIFT;
    marks_of.beyond = RT_MARK_BEYOND;
    marks = &marks_of;
}

/* ---- the game's code --------------------------------------------------------------- */
/* Where the code ends in each 16 MB, or 0. Every module begins at such a boundary (host.c SLOT_SHIFT). */
#define PARTS 256
#define PART (DRAGOON_CODE_SIZE / PARTS)
static u64 code_end[PARTS];
/* The same for all that a module has in memory. */
static u64 image_end[PARTS];
/* Whether a plugin's code is there. Functions of the game's own follow the calling convention: they neither get the flags of
 * a comparison nor return any, and Dragoon leaves them out there. Plugins come from other compilers, and one that was made
 * small may have a comparison in a function that several places share, and the branch behind the call (HDR's has about
 * 1,900 such functions: without this it could not read its own files, and stopped). */
static bool plugin[PARTS];

/* A bit for each instruction (set_bit_at), in memory only where there is code: */
static u8 *held;      /* there is something that makes the engine look whether the run ends there */
static u8 *inlined;   /* the same: rt_inline_hook is called before it */
#define BITS(bytes) ((bytes) / 4 / 8)   /* (how much that takes for so much code) */

static inline bool in_window(u64 pc) { return pc - DRAGOON_CODE < DRAGOON_CODE_SIZE; }

static bool is_code(u64 pc) {
    return in_window(pc) && !(pc & 3) && pc < __atomic_load_n(&code_end[(pc - DRAGOON_CODE) / PART], __ATOMIC_ACQUIRE);
}

static bool fetch(void *, u64 pc, u32 *word) {
    if (!is_code(pc)) return false;
    *word = ld32(pc);
    return true;
}

/* (the tables of the game's switches lie behind its code) */
static bool data(void *, u64 address, u32 *word) {
    if (!in_window(address) || address + 4 > __atomic_load_n(&image_end[(address - DRAGOON_CODE) / PART], __ATOMIC_ACQUIRE)) return false;
    *word = ld32(address);
    return true;
}

/* (any thread. What it says of a part is there before its code is: code_end) */
static bool passes_flags(void *, u64 pc) { return in_window(pc) && plugin[(pc - DRAGOON_CODE) / PART]; }

void dragoon_code(u64 start, u64 size, int of_plugin) {
    if (!in_window(start) || !in_window(start + size) || start % PART) rt_fatal("code at %#llx, where Dragoon has none", (unsigned long long)start);
    table_part(held + BITS(start - DRAGOON_CODE), BITS(size) + 1);
    table_part(inlined + BITS(start - DRAGOON_CODE), BITS(size) + 1);
    for (u64 at = start; at < start + size; at += PART) {
        plugin[(at - DRAGOON_CODE) / PART] = of_plugin;
        __atomic_store_n(&code_end[(at - DRAGOON_CODE) / PART], start + size, __ATOMIC_RELEASE);
    }
}

/* ---- what earlier runs ran ------------------------------------------------------------- */
/* A byte for each instruction. Compiled code notes in its lowest three bits what runs (dragoon_seen), and Dragoon puts all other
 * code out of the way: that is about a tenth of a fight's time. But noting takes time itself, and only code of which nothing is
 * known does it. So what a few fights ran comes with the game (media/dragoon.ran, tools/dev/dragoon_ran.py), which is mostly what
 * all fights run. <modules>/ran.bin has what this PC's runs add, such as a mod's code. The other two bits are for compiling
 * ahead. */
#define RAN 7
#define BEGINS 8    /* a region begins here */
#define RETURNS 16  /* a native function had the guest come back here (hold). A hook there makes the engine drop the regions around
                     * it, so it is better to have it before they are compiled than in the middle of a fight. */
static u8 *ran;
#define RAN_COUNT (480u << 20)   /* (for the first 1.9 GB of code: Dragoon's own code has to be near it, SSBU_DRAGOON_MB) */

/* Its bytes there, or NULL. */
static u8 *ran_of(const RtModule *mod) {
    const u64 at = (mod->base - DRAGOON_CODE) / 4;
    return at + mod->text_size / 4 <= RAN_COUNT ? ran + at : NULL;
}

/* The files have a part for each module: this, then for each byte that is not 0, in order, how many zeros are before it (three
 * bits; 7: and as many more as the bytes after it say, 7 bits each, the lowest first) and the byte itself (five bits). Modules
 * go by their build id: where one is depends on what was loaded before it. */
typedef struct __attribute__((packed)) RanPart { char id[64]; u32 bytes; } RanPart;
typedef struct RanFile { u8 *at; size_t size; } RanFile;
static RanFile shipped, own;
static char own_path[1100];

static RanFile read_ran(const char *path) {
    RanFile r = {};
    FILE *f = fopen(path, "rb");
    if (!f) return r;
    fseek(f, 0, SEEK_END);
    const long bytes = ftell(f);
    rewind(f);
    if (bytes > 0 && (r.at = (u8 *)malloc((size_t)bytes))) r.size = fread(r.at, 1, (size_t)bytes, f);
    fclose(f);
    return r;
}

/* (beside the program, or in media/ for one that was built here) */
static RanFile read_shipped(const char *name) {
    char path[1200];
#ifdef _WIN32
    const DWORD n = GetModuleFileNameA(NULL, path, sizeof path - 32);
    const char to = '\\';
#else
    const ssize_t n = readlink("/proc/self/exe", path, sizeof path - 32);
    const char to = '/';
#endif
    path[n > 0 ? n : 0] = 0;
    char *slash = strrchr(path, to);
    strcpy(slash ? slash + 1 : path, name);
    const RanFile r = read_ran(path);
    snprintf(path, sizeof path, "media/%s", name);
    return r.size ? r : read_ran(path);
}

/* The part after `last`, or the first if that is NULL. NULL if there is none. */
static const RanPart *next_part(const RanFile *r, const RanPart *last) {
    const u8 *at = last ? (const u8 *)(last + 1) + last->bytes : r->at, *end = r->at + r->size;
    const RanPart *part = (const RanPart *)at;
    return at && (size_t)(end - at) >= sizeof *part && (size_t)(end - at) - sizeof *part >= part->bytes ? part : NULL;
}

static bool is_part(const RanPart *part, const RtModule *mod) { return !strncmp(part->id, mod->build_id, sizeof part->id); }

static void take_ran(const RanFile *r, const RtModule *mod) {
    const RanPart *part = NULL;
    while ((part = next_part(r, part))) if (is_part(part, mod)) break;
    u8 *to = ran_of(mod);
    if (!part || !to) return;
    u8 *const end = to + mod->text_size / 4;
    for (const u8 *at = (const u8 *)(part + 1), *stop = at + part->bytes; at < stop; to++) {
        const u8 bits = *at & 31;
        u64 zeros = *at++ >> 5, more;
        if (zeros == 7) for (u32 shift = 0; at < stop && shift < 32; shift += 7) {
            more = *at++;
            zeros += (more & 127) << shift;
            if (more < 128) break;
        }
        if (zeros >= (u64)(end - to)) return;   /* (not this module's) */
        to += zeros;
        *to |= bits;
    }
}

static u8 *put_ran(u8 *out, const u8 *from, u64 count) {
    const u8 *at = from, *const end = from + count, *last = from;
    for (; at < end; at++) {
        if (!*at) continue;
        u64 zeros = (u64)(at - last);
        *out++ = (u8)((zeros < 7 ? zeros : 7) << 5 | (*at & 31));
        if (zeros >= 7) for (zeros -= 7;; zeros >>= 7) {
            *out++ = (u8)((zeros & 127) | (zeros > 127) << 7);
            if (zeros < 128) break;
        }
        last = at + 1;
    }
    return out;
}

static const RtModule *loaded[1024];
static u32 loaded_count;

/* (at exit. Another file first, then its name: a game that is started again meanwhile reads all of it or none) */
static void write_ran(void) {
    size_t room = dragoon_regions(engine, NULL, 0) + 4096, n;
    u64 *pcs = (u64 *)malloc(room * sizeof *pcs);
    if (!pcs) return;
    n = dragoon_regions(engine, pcs, room);
    for (size_t i = 0; i < n && i < room; i++)
        if (pcs[i] - DRAGOON_CODE < RAN_COUNT * 4ull) ran[(pcs[i] - DRAGOON_CODE) / 4] |= BEGINS;
    free(pcs);
    char path[1200];
    snprintf(path, sizeof path, "%s.%d", own_path, (int)GetCurrentProcessId());
    FILE *f = fopen(path, "wb");
    if (!f) return;
    bool good = true;
    for (u32 m = 0; m < loaded_count; m++) {
        const RtModule *mod = loaded[m];
        u8 *const from = ran_of(mod);
        if (!from || strlen(mod->build_id) < 8) continue;   /* (none: nobody could tell which one it is) */
        for (u32 i = 0; i < mod->entry_count; i++) from[mod->entries[i] / 4] &= ~BEGINS;   /* (dragoon_ahead knows them) */
        const u64 count = mod->text_size / 4;
        u8 *out = (u8 *)malloc(sizeof(RanPart) + count);   /* (it never gets longer) */
        if (!out) { good = false; break; }
        RanPart part = {};
        memcpy(part.id, mod->build_id, strnlen(mod->build_id, sizeof part.id));
        part.bytes = (u32)(put_ran(out + sizeof part, from, count) - out - sizeof part);
        memcpy(out, &part, sizeof part);
        if (part.bytes) good &= fwrite(out, sizeof part + part.bytes, 1, f) == 1;
        free(out);
    }
    /* (a module that this run did not load keeps what was known of it) */
    for (const RanPart *part = NULL; (part = next_part(&own, part));) {
        bool there = false;
        for (u32 m = 0; m < loaded_count; m++) there |= is_part(part, loaded[m]);
        if (!there) good &= fwrite(part, sizeof *part + part->bytes, 1, f) == 1;
    }
    good &= !fclose(f);
    if (!good || !MoveFileExA(path, own_path, MOVEFILE_REPLACE_EXISTING)) remove(path);
}

/* ---- how often code runs ----------------------------------------------------------------- */
/* Weights: a byte for each instruction that says how often it runs, and for a branch how often it is taken (dragoon_weights). With
 * them Dragoon puts code that runs one after the other next to each other, so less of it has to be fetched and fewer jumps are
 * guessed wrong. They come with the game (media/dragoon.weights, tools/dev/dragoon_weights.py), from fights counted with
 * SSBU_DRAGOON_PROFILE=<file>: what is hot is nearly the same with all fighters and on all stages. SSBU_DRAGOON_WEIGHTS=<file>
 * takes others, 0 none. The file has a part for each module like the ones above, with for each byte that is not 0 how many zeros
 * are before it (7 bits a byte, the lowest first) and the byte. */
static u8 *weights;
static RanFile weighed;
static u32 places;    /* that have a weight */
static u32 *counts;   /* three for each instruction: how often it ran, was taken, was not taken */

static void take_weights(const RtModule *mod) {
    const RanPart *part = NULL;
    while ((part = next_part(&weighed, part))) if (is_part(part, mod)) break;
    const u64 from = (mod->base - DRAGOON_CODE) / 4, count = mod->text_size / 4;
    if (!weights || !part || from + count > RAN_COUNT) return;
    u64 i = 0;
    for (const u8 *at = (const u8 *)(part + 1), *stop = at + part->bytes; at < stop; i++) {
        u64 zeros = 0;
        for (u32 shift = 0; at < stop && shift < 32; shift += 7) {
            zeros |= (u64)(*at & 127) << shift;
            if (*at++ < 128) break;
        }
        if (at == stop || zeros >= count - i) return;   /* (not this module's) */
        weights[from + (i += zeros)] = *at++;
        places++;
    }
}

/* What ran before is not part of it: menus, loading. (Other threads run meanwhile, so a few counts may stay.) */
void dragoon_profile_clear(void) {
    for (u32 m = 0; counts && m < loaded_count; m++) {
        const u64 from = (loaded[m]->base - DRAGOON_CODE) / 4, count = loaded[m]->text_size / 4;
        if (from + count > RAN_COUNT) continue;
        for (u32 *at = counts + from * 3, *end = at + count * 3; at < end; at++) if (*at) *at = 0;
    }
}

/* For each module its build id and how many follow, then for each instruction that ran which one it is and its counts. */
static void write_counts(void) {
    FILE *f = fopen(getenv("SSBU_DRAGOON_PROFILE"), "wb");
    if (!f) return;
    for (u32 m = 0; m < loaded_count; m++) {
        const RtModule *mod = loaded[m];
        const u64 from = (mod->base - DRAGOON_CODE) / 4, count = mod->text_size / 4;
        if (from + count > RAN_COUNT || strlen(mod->build_id) < 8) continue;
        RanPart part = {};
        memcpy(part.id, mod->build_id, strnlen(mod->build_id, sizeof part.id));
        const long head = ftell(f);
        fwrite(&part, sizeof part, 1, f);
        for (u64 i = 0; i < count; i++) {
            const u32 *c = counts + (from + i) * 3, line[4] = {(u32)i, c[0], c[1], c[2]};
            if (line[1] | line[2] | line[3]) part.bytes += (u32)fwrite(line, sizeof line, 1, f);
        }
        fseek(f, head, SEEK_SET);
        fwrite(&part, sizeof part, 1, f);
        fseek(f, 0, SEEK_END);
    }
    fclose(f);
}

/* ---- compiling ahead --------------------------------------------------------------------- */
static SRWLOCK hooks = SRWLOCK_INIT;   /* (what `held` and `inlined` say is what the engine has) */
static void hold(u64 back);

/* HFSort / C3 call-chain clustering over the `ran` prefix of a module's precompile list, grouped under
 * `mod->entries` so function heads always compile before internal entries (avoiding Around::taken splits).
 * Kept free of C++ STL containers so Windows links without libcpmt.lib (deps/msvc ships only the C runtime). */
struct C3PcGroup { u64 pc; u32 grp; };
struct C3Edge { u32 caller; u64 weight; };
struct C3EdgeList { C3Edge *data; u32 len, cap; };
struct C3U32List { u32 *data; u32 len, cap; };
struct C3OrderItem { u32 idx; u64 weight; };
struct C3ClusterItem { u32 cid; u64 weight, size, first_key; };

static int c3_cmp_u64(const void *a, const void *b) {
    u64 x = *(const u64 *)a, y = *(const u64 *)b;
    return (x > y) - (x < y);
}
static int c3_cmp_pcg(const void *a, const void *b) {
    const C3PcGroup *x = (const C3PcGroup *)a, *y = (const C3PcGroup *)b;
    if (x->pc != y->pc) return (x->pc > y->pc) - (x->pc < y->pc);
    return (x->grp > y->grp) - (x->grp < y->grp);
}
static int c3_cmp_order(const void *a, const void *b) {
    const C3OrderItem *x = (const C3OrderItem *)a, *y = (const C3OrderItem *)b;
    if (x->weight != y->weight) return (x->weight < y->weight) - (x->weight > y->weight);
    return (x->idx > y->idx) - (x->idx < y->idx);
}
static int c3_cmp_cluster(const void *a, const void *b) {
    const C3ClusterItem *x = (const C3ClusterItem *)a, *y = (const C3ClusterItem *)b;
    int hx = x->weight > 0, hy = y->weight > 0;
    if (hx != hy) return hy - hx;
    if (!hx) return (x->first_key > y->first_key) - (x->first_key < y->first_key);
    double lx = (double)x->weight * (double)y->size, ly = (double)y->weight * (double)x->size;
    if (lx != ly) return (lx < ly) - (lx > ly);
    return (x->cid > y->cid) - (x->cid < y->cid);
}
static size_t c3_unique_u64(u64 *a, size_t n) {
    if (n < 2) return n;
    size_t w = 1;
    for (size_t i = 1; i < n; i++) if (a[i] != a[w - 1]) a[w++] = a[i];
    return w;
}
static size_t c3_upper_u64(const u64 *a, size_t n, u64 v) {
    size_t lo = 0, hi = n;
    while (lo < hi) { size_t m = lo + (hi - lo) / 2; if (a[m] <= v) lo = m + 1; else hi = m; }
    return lo;
}
static size_t c3_lower_pcg(const C3PcGroup *a, size_t n, u64 pc) {
    size_t lo = 0, hi = n;
    while (lo < hi) { size_t m = lo + (hi - lo) / 2; if (a[m].pc < pc) lo = m + 1; else hi = m; }
    return lo;
}
static void c3_u32_push(C3U32List *l, u32 v) {
    if (l->len == l->cap) {
        l->cap = l->cap ? l->cap * 2 : 4;
        l->data = (u32 *)realloc(l->data, (size_t)l->cap * sizeof *l->data);
    }
    l->data[l->len++] = v;
}
static void c3_edge_add(C3EdgeList *l, u32 caller, u64 ew) {
    for (u32 i = 0; i < l->len; i++) if (l->data[i].caller == caller) { l->data[i].weight += ew; return; }
    if (l->len == l->cap) {
        l->cap = l->cap ? l->cap * 2 : 4;
        l->data = (C3Edge *)realloc(l->data, (size_t)l->cap * sizeof *l->data);
    }
    l->data[l->len++] = {caller, ew};
}

static void order_by_c3(const RtModule *mod, u64 *pcs, size_t count) {
    if (count < 2) return;
    qsort(pcs, count, sizeof *pcs, c3_cmp_u64);
    count = c3_unique_u64(pcs, count);

    size_t nfuncs = mod->entry_count;
    u64 *funcs = nfuncs ? (u64 *)malloc(nfuncs * sizeof *funcs) : NULL;
    for (size_t i = 0; i < nfuncs; i++) funcs[i] = mod->base + mod->entries[i];
    if (nfuncs) { qsort(funcs, nfuncs, sizeof *funcs, c3_cmp_u64); nfuncs = c3_unique_u64(funcs, nfuncs); }

    struct Group { u64 key; u64 end_limit; size_t m0, mlen; };
    Group *groups = (Group *)malloc(count * sizeof *groups);
    u64 *members = (u64 *)malloc(count * sizeof *members);
    size_t n = 0;
    for (size_t i = 0; i < count; i++) {
        const u64 p = pcs[i];
        u64 key = p, end_limit = p + 4096;
        if (nfuncs) {
            size_t pos = c3_upper_u64(funcs, nfuncs, p);
            if (pos > 0) {
                const u64 fstart = funcs[pos - 1];
                if (p - fstart < 65536) {
                    key = fstart;
                    end_limit = (pos < nfuncs && funcs[pos] < fstart + 16384) ? funcs[pos] : (fstart + 16384);
                }
            }
        }
        members[i] = p;
        if (n > 0 && groups[n - 1].key == key) groups[n - 1].mlen++;
        else groups[n++] = {key, end_limit, i, 1};
    }
    free(funcs);
    if (n < 2) { free(groups); free(members); return; }

    C3PcGroup *pc_to_group = (C3PcGroup *)malloc((count + n) * sizeof *pc_to_group);
    size_t npcg = 0;
    for (size_t g = 0; g < n; g++) {
        pc_to_group[npcg++] = {groups[g].key, (u32)g};
        for (size_t k = 0; k < groups[g].mlen; k++) pc_to_group[npcg++] = {members[groups[g].m0 + k], (u32)g};
    }
    qsort(pc_to_group, npcg, sizeof *pc_to_group, c3_cmp_pcg);
    {
        size_t w = 1;
        for (size_t i = 1; i < npcg; i++)
            if (pc_to_group[i].pc != pc_to_group[w - 1].pc || pc_to_group[i].grp != pc_to_group[w - 1].grp)
                pc_to_group[w++] = pc_to_group[i];
        npcg = w;
    }

    auto spot_weight = [&](u64 pc) -> u64 {
        const u64 idx = (pc - DRAGOON_CODE) / 4;
        if (idx >= RAN_COUNT) return 0;
        if (weights) {
            const u8 hot = weights[idx] & 0x0Fu;
            if (hot) return 16ull << (hot - 1);
        }
        return (ran && (ran[idx] & RAN)) ? 1 : 0;
    };

    u64 *node_weight = (u64 *)calloc(n, sizeof *node_weight);
    u64 *node_size = (u64 *)malloc(n * sizeof *node_size);
    C3EdgeList *callers = (C3EdgeList *)calloc(n, sizeof *callers);
    const u64 mod_end = mod->base + mod->text_size;

    for (size_t u = 0; u < n; u++) {
        const u64 start = members[groups[u].m0];
        const u64 last_m = members[groups[u].m0 + groups[u].mlen - 1];
        const u64 next_g = (u + 1 < n) ? members[groups[u + 1].m0] : (last_m + 2048);
        u64 span = last_m + 512;
        if (next_g > span) span = next_g;
        u64 limit = groups[u].end_limit < span ? groups[u].end_limit : span;
        if (limit > mod_end) limit = mod_end;
        u64 len = limit > start ? (limit - start) : 256;
        if (len > 16384) len = 16384;
        const u64 scan_end = start + len;
        u64 w_max = spot_weight(start);
        u32 scanned = 0, hot_insns = 0;
        for (u64 pc = start; pc < scan_end; pc += 4) {
            if (!is_code(pc)) break;
            const u32 word = ld32(pc);
            scanned++;
            const u64 sw = spot_weight(pc);
            if (sw > w_max) w_max = sw;
            if (sw > 0) hot_insns++;
            if ((word >> 26) == 0x25u) {
                i64 disp = (i64)(word & 0x03FFFFFFu) << 2;
                if (disp & (1ll << 27)) disp |= ~((1ll << 28) - 1);
                const u64 target = (u64)((i64)pc + disp);
                size_t pos = c3_lower_pcg(pc_to_group, npcg, target);
                if (pos < npcg && pc_to_group[pos].pc == target) {
                    const u32 v = pc_to_group[pos].grp;
                    if (v != u) {
                        const u64 ew = sw > 0 ? sw : (w_max > 0 ? w_max : 1);
                        c3_edge_add(&callers[v], (u32)u, ew);
                    }
                }
            }
        }
        node_weight[u] = w_max;
        u64 sz = (u64)(hot_insns > 0 ? hot_insns : scanned) * 16;
        node_size[u] = sz > 32 ? sz : 32;
    }
    free(pc_to_group);

    C3OrderItem *order = (C3OrderItem *)malloc(n * sizeof *order);
    u32 *cluster_of = (u32 *)malloc(n * sizeof *cluster_of);
    C3U32List *clusters = (C3U32List *)calloc(n, sizeof *clusters);
    u64 *c_weight = (u64 *)malloc(n * sizeof *c_weight);
    u64 *c_size = (u64 *)malloc(n * sizeof *c_size);
    for (size_t i = 0; i < n; i++) {
        order[i] = {(u32)i, node_weight[i]};
        cluster_of[i] = (u32)i;
        c3_u32_push(&clusters[i], (u32)i);
        c_weight[i] = node_weight[i];
        c_size[i] = node_size[i];
    }
    qsort(order, n, sizeof *order, c3_cmp_order);

    const u64 kMaxCluster = 1024ull * 1024ull;
    for (size_t oi = 0; oi < n; oi++) {
        const u32 v = order[oi].idx;
        if (node_weight[v] == 0 || callers[v].len == 0) continue;
        const u32 cv = cluster_of[v];
        u32 best_u = UINT32_MAX;
        u64 best_w = 0;
        for (u32 ei = 0; ei < callers[v].len; ei++) {
            u32 u = callers[v].data[ei].caller;
            u64 ew = callers[v].data[ei].weight;
            if (cluster_of[u] == cv || node_weight[u] == 0) continue;
            if (ew > best_w) { best_w = ew; best_u = u; }
        }
        if (best_u == UINT32_MAX) continue;
        const u32 cu = cluster_of[best_u];
        const u64 new_size = c_size[cu] + c_size[cv];
        if (new_size > kMaxCluster) continue;
        const u64 new_weight = c_weight[cu] + c_weight[cv];
        auto ok = [&](u64 cw, u64 cs) { return (double)new_weight * (double)cs * 8.0 >= (double)cw * (double)new_size; };
        if (!ok(c_weight[cu], c_size[cu]) || !ok(c_weight[cv], c_size[cv])) continue;
        for (u32 k = 0; k < clusters[cv].len; k++) {
            u32 node = clusters[cv].data[k];
            cluster_of[node] = cu;
            c3_u32_push(&clusters[cu], node);
        }
        clusters[cv].len = 0;
        c_weight[cu] = new_weight;
        c_size[cu] = new_size;
    }

    C3ClusterItem *active = (C3ClusterItem *)malloc(n * sizeof *active);
    size_t nactive = 0;
    for (size_t i = 0; i < n; i++)
        if (clusters[i].len > 0)
            active[nactive++] = {(u32)i, c_weight[i], c_size[i], groups[clusters[i].data[0]].key};
    qsort(active, nactive, sizeof *active, c3_cmp_cluster);

    size_t out_i = 0;
    for (size_t ai = 0; ai < nactive; ai++) {
        u32 cid = active[ai].cid;
        for (u32 k = 0; k < clusters[cid].len; k++) {
            u32 node = clusters[cid].data[k];
            for (size_t m = 0; m < groups[node].mlen; m++) pcs[out_i++] = members[groups[node].m0 + m];
        }
    }

    free(active);
    for (size_t i = 0; i < n; i++) { free(callers[i].data); free(clusters[i].data); }
    free(callers); free(clusters); free(order); free(cluster_of);
    free(c_weight); free(c_size); free(node_weight); free(node_size);
    free(groups); free(members);
}

static volatile u32 ahead_gen, ahead_trimmed;

void dragoon_ahead(const RtModule *mod) {
    for (u64 at = mod->base; at < mod->base + mod->image_size; at += PART)
        __atomic_store_n(&image_end[(at - DRAGOON_CODE) / PART], mod->base + mod->image_size, __ATOMIC_RELEASE);
    take_ran(&shipped, mod);
    take_ran(&own, mod);
    take_weights(mod);
    if (loaded_count < sizeof loaded / sizeof *loaded) loaded[loaded_count++] = mod;
    if (!ahead) return;
    u8 *const from = ran_of(mod);
    const u64 count = from ? mod->text_size / 4 : 0;
    size_t n = 0, room = from ? 0 : mod->entry_count;
    for (u32 i = 0; i < mod->entry_count && from; i++) from[mod->entries[i] / 4] |= BEGINS;
    for (u64 i = 0; i < count; i++) room += (from[i] & (BEGINS | RETURNS)) != 0;
    u64 *pcs = (u64 *)malloc((room + 1) * sizeof *pcs);
    if (!pcs) return;
    for (u32 i = 0; i < mod->entry_count && !from; i++)
        if (!rt_native_at(mod->base + mod->entries[i])) pcs[n++] = mod->base + mod->entries[i];
    const char *ro = getenv("SSBU_DRAGOON_RAN_ONLY");
    const bool ran_only = !(ro && *ro == '0');
    /* What has run comes first: the game is more likely to need it soon. When we already have RAN data
     * for this module (`ran_n > 0`), skip never-run code so workers do not spend tens of seconds and
     * hundreds of MB on dead functions; unseen modules (`ran_n == 0`) still precompile in full. */
    size_t ran_n = 0;
    for (int later = 0; later < 2; later++) {
        for (u64 i = 0; i < count; i++) {
            const u64 pc = mod->base + i * 4;
            if (!(from[i] & (BEGINS | RETURNS)) || !(from[i] & RAN) != later || rt_native_at(pc)) continue;
            if (later == 0 || !ran_only || ran_n == 0) pcs[n++] = pc;
        }
        if (later == 0) ran_n = n;
    }
    const char *c3 = getenv("SSBU_DRAGOON_C3");
    const char *c3_alt = getenv("DRAGOON_C3");
    const bool want_c3 = !(c3 && *c3 == '0') && !(c3_alt && *c3_alt == '0');
    if (want_c3 && weights && ran_n >= 2) order_by_c3(mod, pcs, ran_n);
    dragoon_precompile(engine, pcs, n, NULL);
    free(pcs);
    __atomic_add_fetch(&ahead_gen, 1, __ATOMIC_RELEASE);
}

void dragoon_trim_if_idle(void) {
#ifdef __linux__
    u32 g = __atomic_load_n(&ahead_gen, __ATOMIC_ACQUIRE);
    if (!engine || g == __atomic_load_n(&ahead_trimmed, __ATOMIC_RELAXED)) return;
    static u32 ticks;
    if ((++ticks & 31) != 0) return;
    if (dragoon_get_stats(engine).waiting == 0) {
        if (__atomic_exchange_n(&ahead_trimmed, g, __ATOMIC_ACQ_REL) != g) malloc_trim(0);
    }
#endif
}

void dragoon_changed(u64 start, u64 size) { dragoon_invalidate(engine, start, size); }

/* ---- stubs ---------------------------------------------------------------------------- */
/* Host functions made as they are needed: `target(cpu, argument)`. */
#define STUB 32
#define STUBS (1u << 20)
#define STUB_CHUNK (64u << 10)
static u8 *stubs;
static u32 stub_count, stubs_committed;
static SRWLOCK stubs_lock = SRWLOCK_INIT;

static void stubs_ensure(u32 need) {
    if (need <= __atomic_load_n(&stubs_committed, __ATOMIC_ACQUIRE)) return;
    AcquireSRWLockExclusive(&stubs_lock);
    while (stubs_committed < need) {
        u32 chunk = STUB_CHUNK;
        if (stubs_committed + chunk > STUBS * STUB) chunk = STUBS * STUB - stubs_committed;
        if (!VirtualAlloc(stubs + stubs_committed, chunk, MEM_COMMIT, PAGE_EXECUTE_READWRITE))
            rt_fatal("no executable memory for stubs");
        __atomic_store_n(&stubs_committed, stubs_committed + chunk, __ATOMIC_RELEASE);
    }
    ReleaseSRWLockExclusive(&stubs_lock);
}

static GuestFn *stub(void (*target)(Cpu *, u64), u64 argument) {
    u32 i = __atomic_fetch_add(&stub_count, 1, __ATOMIC_RELAXED);
    if (i >= STUBS) rt_fatal("too many stubs for guest functions");
    stubs_ensure((i + 1) * STUB);
    u8 *p = stubs + (size_t)i * STUB;
    memset(p, 0xCC, STUB);
#ifdef _WIN32
    p[0] = 0x48; p[1] = 0xBA; memcpy(p + 2, &argument, 8);   /* mov rdx, argument */
#else
    p[0] = 0x48; p[1] = 0xBE; memcpy(p + 2, &argument, 8);   /* mov rsi, argument */
#endif
    p[10] = 0x48; p[11] = 0xB8; memcpy(p + 12, &target, 8);  /* mov rax, target */
    p[20] = 0xFF; p[21] = 0xE0;                              /* jmp rax */
    return (GuestFn *)p;
}

/* What a function that stub() made calls, and with what argument; NULL for any other function. */
static void (*stub_target(GuestFn *fn, u64 *argument))(Cpu *, u64) {
    const u8 *p = (const u8 *)fn;
    if (!p || p - stubs < 0 || p - stubs >= (ptrdiff_t)__atomic_load_n(&stubs_committed, __ATOMIC_ACQUIRE)) return NULL;
    void (*target)(Cpu *, u64);
    memcpy(argument, p + 2, 8);
    memcpy(&target, p + 12, 8);
    return target;
}

/* ---- running ---------------------------------------------------------------------------- */
static thread_local Cpu *current;   /* whose guest code this thread runs, or ran last */

#ifdef _WIN32
/* Threads that have run guest code: a crash is reported by another thread than the one it happened on. */
static struct { DWORD thread; Cpu **current; } seen[4096];
static u32 seen_count;
static thread_local bool noted;

static void note_thread(void) {
    noted = true;
    u32 i = __atomic_fetch_add(&seen_count, 1, __ATOMIC_RELAXED);
    if (i >= sizeof seen / sizeof *seen) return;   /* (reports go without) */
    seen[i].current = &current;
    __atomic_store_n(&seen[i].thread, GetCurrentThreadId(), __ATOMIC_RELEASE);
}
#endif

/* (a function of its own: the caller may have changed threads since it last asked where `current` is) */
static __attribute__((noinline)) void runs_here(Cpu *c) {
    current = c;
#ifdef _WIN32
    if (!noted) note_thread();
#endif
}

#define GOES_ON 1      /* (in Cpu.called: with the original. No function is there) */
#define TAIL_CALL 2    /* (in Cpu.called: continue at c->pc at depth 0, dragoon_tail_call) */
#define RETRY_CALL 3   /* (in Cpu.called: yield slice and re-enter same HLE call on wake) */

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
        if (dragoon_arm64_interpret(&registers, marks, c, &c->pc, p->words[i]).kind != DRAGOON_ARM64_DONE)
            rt_fatal("a code patch at %#llx has an instruction that it cannot have", (unsigned long long)pc);
    }
    return pc + 4;
}

static bool bit_at(const u8 *bits, u64 addr) {
    u64 i = (addr - DRAGOON_CODE) / 4;
    return __atomic_load_n(&bits[i >> 3], __ATOMIC_ACQUIRE) >> (i & 7) & 1;
}

static void set_bit_at(u8 *bits, u64 addr) {
    u64 i = (addr - DRAGOON_CODE) / 4;
    __atomic_fetch_or(&bits[i >> 3], (u8)(1 << (i & 7)), __ATOMIC_RELEASE);
}

static void hold(u64 back) {
    if (!is_code(back)) return;   /* (0, as from rt_call: the engine always comes back for that) */
    if (bit_at(held, back)) return;
    AcquireSRWLockExclusive(&hooks);
    if (!bit_at(held, back)) {
        if (!rt_native_at(back)) dragoon_hook_call(engine, back, maybe_back, NULL);   /* (else the engine stops there anyway) */
        set_bit_at(held, back);
        const u64 i = (back - DRAGOON_CODE) / 4;
        if (i < RAN_COUNT) __atomic_fetch_or(&ran[i], RETURNS, __ATOMIC_RELAXED);
    }
    ReleaseSRWLockExclusive(&hooks);
}

void dragoon_inline(u64 addr) {
    if (!is_code(addr)) return;
    AcquireSRWLockExclusive(&hooks);
    set_bit_at(inlined, addr);
    dragoon_hook_stop(engine, addr, 1);   /* (also instead of a leaf: only go_on calls rt_inline_hook) */
    if (!rt_native_at(addr)) set_bit_at(held, addr);
    ReleaseSRWLockExclusive(&hooks);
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
            AcquireSRWLockExclusive(&hooks);
            dragoon_hook_call(engine, addr, maybe_back, (void *)p);
            set_bit_at(held, addr);
            ReleaseSRWLockExclusive(&hooks);
        }
    }
}

/* Native functions that only look at memory and registers. Compiled code calls them without coming back here. */
#define LEAVES 64
static GuestFn *leaves[LEAVES] = {
    hle_memcpy, hle_memmove, hle_memset, hle_memcmp, hle_memchr, hle_strlen, hle_strcmp, hle_strncmp, hle_strchr, hle_strcpy,
    dragoon_tick, hle__ZN2nn3hid15GetNpadStyleSetERKj, hle__ZN2nn3hid19GetTouchScreenStateILm16EEEvPNS0_16TouchScreenStateIXT_EEE,
    hle__ZN2nn3hid21GetSixAxisSensorStateEPNS0_18SixAxisSensorStateERKNS0_19SixAxisSensorHandleE, hle__ZN2nn2pl8IsVrModeEv};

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
    c->called = pc;
    in_leaf = true;
    ((GuestFn *)fn)(c);
    in_leaf = false;
    const u64 how = c->called;
    c->called = 0;
    if (__builtin_expect(how == GOES_ON, 0)) return DRAGOON_ORIGINAL;
    if (__builtin_expect(how == RETRY_CALL, 0)) { c->stop = 1; return pc; }
    return c->x[30];
}

void dragoon_watch(u64 addr, GuestFn *fn) {
    if (is_leaf(fn) && !(is_code(addr) && bit_at(inlined, addr))) dragoon_hook_call(engine, addr, call_leaf, (void *)fn);
    else dragoon_hook_stop(engine, addr, 1);
}

/* An instruction that Dragoon leaves to the emulator. */
static void system_instruction(Cpu *c, u64 pc) {
    u32 w = ld32(pc);
    dragoon_arm64_step s = dragoon_arm64_interpret(&registers, marks, c, &c->pc, w);
    switch (s.kind) {
    case DRAGOON_ARM64_DONE: return;
    case DRAGOON_ARM64_SYSTEM: {
        rt_svc(c, s.number);
        runs_here(c);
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

static void enter(Cpu *c, u64 at);
static void enter_original(Cpu *c, u64 at);

static bool go_on(Cpu *c, const u64 back, const u64 bottom, bool original, bool slice) {
    for (;;) {
        if (slice && __atomic_load_n(&c->stop, __ATOMIC_ACQUIRE)) {
            c->run_original = original ? 1 : 0;
            return false;
        }
        if (c->pc == DRAGOON_HOOK_RETURN) {
            while (c->pc == DRAGOON_HOOK_RETURN) {
                /* Match the topmost hook for the current stack pointer (fiber-safe), pruning any
                 * strictly deeper frames on the same stack skipped by guest longjmp / exception unwind. */
                int idx = (int)c->ret_depth - 1;
                while (idx >= 0 && c->ret_hooks[idx].sp != c->sp) idx--;
                if (idx < 0) rt_fatal("dragoon: hit DRAGOON_HOOK_RETURN with no matching return hook (sp=%#llx, depth=%u)",
                                      (unsigned long long)c->sp, c->ret_depth);
                const DragoonRetHook h = c->ret_hooks[idx];
                for (u32 j = (u32)idx; j + 1 < c->ret_depth; j++) c->ret_hooks[j] = c->ret_hooks[j + 1];
                c->ret_depth--;
                /* Prune unwound frames on the same stack (within 4 MiB below c->sp). */
                u32 keep = 0;
                for (u32 j = 0; j < c->ret_depth; j++) {
                    const u64 sp = c->ret_hooks[j].sp;
                    if (!(c->sp > sp && c->sp - sp < (4ull << 20))) c->ret_hooks[keep++] = c->ret_hooks[j];
                }
                c->ret_depth = keep;
                c->pc = h.lr;
                c->x[30] = h.lr;
                c->called = 0;
                if (h.post) h.post(c, h.user);
                runs_here(c);
                if (c->pc == back && c->sp == bottom) return true;
                if (slice && __atomic_load_n(&c->stop, __ATOMIC_ACQUIRE)) {
                    c->run_original = 0;
                    return false;
                }
            }
            continue;
        }
        if (original && is_code(c->pc) && bit_at(inlined, c->pc)) {
            const u64 at = c->pc;
            rt_inline_hook(c, at);   /* (guest code, which may do anything) */
            runs_here(c);
            original = c->pc == at;   /* (a native one may have it go on elsewhere: rt_inline_native) */
        }
        const u64 start_pc = c->pc;
        const bool was_original = original;
        dragoon_event e = original ? dragoon_run_original(engine, c) : dragoon_run(engine, c);
        original = false;
        if (marks) kernel_rb_passed(c->thread);   /* (compiled code has written all that it has marked) */
        const u64 pc = c->pc;
        if (pc == DRAGOON_HOOK_RETURN) continue;
        if (pc == back && c->sp == bottom) return true;
        if (e.kind == DRAGOON_STOPPED) {
            if (was_original && pc == start_pc) original = true;
            if (slice) { c->run_original = original ? 1 : 0; return false; }
            continue;
        }
        if (e.kind == DRAGOON_DEADLINE) {
            if (was_original && pc == start_pc) original = true;
            continue;
        }
        if (e.kind == DRAGOON_INTERPRET && is_code(pc)) {
            system_instruction(c, pc);
            continue;
        }
        GuestFn *fn = rt_native_at(pc);
        if (!fn) {
            if (e.kind == DRAGOON_HOOK) { original = true; continue; }   /* (an inline hook, or what was here is gone) */
            fn = rt_lookup(pc);   /* (a new fighter's address range, or it says what is wrong) */
        }
        /* Unwind jump never returns. If the frame it goes to is in this run, no host frame is in the way. */
        if (fn == rt_unwind_jumpto && ld64(c->x[0] + 0xF8) < bottom) { original = true; continue; }
        /* A plugin's hook, or what a hook calls as the original: the guest's code too, which returns by itself. This run goes on
         * there. A run of its own would still be open when a fighter's script waits inside the hook: the script has a stack of its
         * own, the guest goes back to the one that started it, and only the innermost run's end is known (maybe_back). So the runs
         * around it would miss theirs: a hidden frame (draw_late_hidden_frame) went on into the main loop, which then waited for
         * good for a lock that it had itself. Such a run is not scheduled in slices either (`slice`). */
        {
            u64 at;
            void (*const target)(Cpu *, u64) = stub_target(fn, &at);
            if (target == enter_original || (target == enter && at != pc)) {
                c->pc = at;
                original = target == enter_original;
                continue;
            }
        }
        const u64 next = c->x[30];
        const u32 saved_floor = c->ret_floor;
        c->ret_floor = c->ret_depth;
        c->called = pc;
        fn(c);
        c->ret_floor = saved_floor;
        runs_here(c);   /* (another fiber may have run on this thread, or this one is on another thread now) */
        const u64 how = c->called;
        c->called = 0;
        if (__builtin_expect(how == GOES_ON, 0)) {
            c->pc = pc;
            original = true;
            continue;
        }
        if (__builtin_expect(how == TAIL_CALL, 0)) {
            original = (c->pc == pc);
            continue;
        }
        if (__builtin_expect(how == RETRY_CALL, 0)) {
            c->pc = pc;
            if (slice) return false;
            continue;
        }
        c->pc = (c->x[30] == DRAGOON_HOOK_RETURN) ? DRAGOON_HOOK_RETURN : next;
        if (c->pc == back && c->sp == bottom) return true;
    }
}

static void prepare(Cpu *c) {
    c->next = DRAGOON_NO_NEXT;
    c->exclusive = DRAGOON_ARM64_NOTHING;
    c->deadline = INT64_MAX;
    c->table = dragoon_table(engine);
}

/* go_on, until the run is over. False if a native function was left for the guest's code at *at instead: by a longjmp, or by a
 * guest's exception (hle_unwind.c), to a frame of this run. */
#ifdef _WIN32
static int in_this_run(EXCEPTION_POINTERS *e, u64 bottom, u64 *at) {
    const EXCEPTION_RECORD *r = e->ExceptionRecord;
    if (r->ExceptionCode != RT_EH_CODE || r->NumberParameters < 2 || r->ExceptionInformation[1] >= bottom) return EXCEPTION_CONTINUE_SEARCH;
    *at = r->ExceptionInformation[0];
    return EXCEPTION_EXECUTE_HANDLER;
}

static bool finish(Cpu *c, u64 back, u64 bottom, bool original, bool slice, bool *returned, u64 *at) {
    __try {
        *returned = go_on(c, back, bottom, original, slice);
    } __except (in_this_run(GetExceptionInformation(), bottom, at)) {
        return false;
    }
    return true;
}
#else
static bool finish(Cpu *c, u64 back, u64 bottom, bool original, bool slice, bool *returned, u64 *at) {
    try {
        *returned = go_on(c, back, bottom, original, slice);
        return true;
    } catch (const RtEhSignal &e) {
        if (e.sp >= bottom) throw;
        *at = e.lp;
        return false;
    }
}
#endif

static u32 deepest;   /* the most runs one inside another (dragoon_status: about right is enough) */

static void run(Cpu *c, u64 at, bool original) {
    if (__builtin_expect(in_leaf, 0)) rt_fatal("the native function at %#llx is a leaf (dragoon_leaf), but it runs the guest's code at %#llx", (unsigned long long)c->called, (unsigned long long)at);
    /* (a new fiber starts with its own entry as the return address: it is never left that way) */
    const u64 back = c->x[30] == at ? UINT64_MAX : c->x[30], bottom = c->sp, outer_pc = c->pc, outer_back = c->back, outer_bottom = c->bottom;
    const u32 depth = c->depth + 1, outer_orig = c->run_original;
    if (!c->table) prepare(c);
    if (depth > __atomic_load_n(&deepest, __ATOMIC_RELAXED)) __atomic_store_n(&deepest, depth, __ATOMIC_RELAXED);
    hold(back);
    runs_here(c);
    c->pc = at;
    c->run_original = 0;
    bool returned = false;
    for (;;) {
        c->back = back;
        c->bottom = bottom;
        c->depth = depth;
        c->called = 0;
        if (finish(c, back, bottom, original, false, &returned, &at)) break;
        runs_here(c);
        c->pc = at;
        original = false;
    }
    c->pc = outer_pc;
    c->back = outer_back;
    c->bottom = outer_bottom;
    c->run_original = outer_orig;
    c->depth = depth - 1;
}

int dragoon_run_slice(Cpu *c, u64 back, u64 bottom) {
    const u32 depth = c->depth + 1;
    if (!c->table) prepare(c);
    if (depth > __atomic_load_n(&deepest, __ATOMIC_RELAXED)) __atomic_store_n(&deepest, depth, __ATOMIC_RELAXED);
    hold(back);
    runs_here(c);
    bool returned = false;
    bool orig = c->run_original != 0;
    c->run_original = 0;
    u64 at = c->pc;
    for (;;) {
        c->back = back;
        c->bottom = bottom;
        c->depth = depth;
        c->called = 0;
        if (finish(c, back, bottom, orig, true, &returned, &at)) break;
        runs_here(c);
        c->pc = at;
        orig = false;
    }
    c->depth = depth - 1;
    return returned ? 1 : 0;
}

void dragoon_retry_call(Cpu *c) {
    if (c->called) c->called = RETRY_CALL;
}

static void enter(Cpu *c, u64 at) { run(c, at, false); }
static void enter_original(Cpu *c, u64 at) { run(c, at, true); }

/* dragoon_enter's stub for each instruction that has one, in pieces that are made when they are needed */
#define PIECE 4096
static GuestFn **entered[DRAGOON_CODE_SIZE / 4 / PIECE];

GuestFn *dragoon_enter(u64 addr) {
    if (!is_code(addr)) rt_fatal("indirect call to %#llx, which is not code", (unsigned long long)addr);
    const u64 i = (addr - DRAGOON_CODE) / 4;
    GuestFn **piece = __atomic_load_n(&entered[i / PIECE], __ATOMIC_ACQUIRE);
    if (!piece) {
        GuestFn **other = NULL, **made = (GuestFn **)calloc(PIECE, sizeof *made);
        if (!made) rt_fatal("no memory for Dragoon's tables");
        const bool first = __atomic_compare_exchange_n(&entered[i / PIECE], &other, made, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
        if (!first) free(made);
        piece = first ? made : other;
    }
    GuestFn **at = &piece[i % PIECE], *fn = __atomic_load_n(at, __ATOMIC_ACQUIRE);
    if (fn) return fn;
    fn = stub(enter, addr);
    GuestFn *none = NULL;
    return __atomic_compare_exchange_n(at, &none, fn, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE) ? fn : none;
}

GuestFn *dragoon_original(u64 addr) { return stub(enter_original, addr); }

void dragoon_hook_after(Cpu *c, void (*post)(Cpu *c, u64 user), u64 user) {
    u32 keep = 0;
    for (u32 j = 0; j < c->ret_depth; j++) {
        const u64 sp = c->ret_hooks[j].sp;
        if (!(c->sp > sp && c->sp - sp < (4ull << 20))) c->ret_hooks[keep++] = c->ret_hooks[j];
    }
    c->ret_depth = keep;
    if (c->ret_depth >= DRAGOON_RET_HOOKS_MAX) rt_fatal("dragoon_hook_after: return-hook stack overflow (%u)", c->ret_depth);
    c->ret_hooks[c->ret_depth++] = {c->x[30], c->sp, post, user};
    c->x[30] = DRAGOON_HOOK_RETURN;
}

static void call_orig_with_hooks(Cpu *c, GuestFn *orig) {
    const u32 floor = c->called ? c->ret_floor : 0;
    DragoonRetHook popped[DRAGOON_RET_HOOKS_MAX];
    u32 n = 0;
    while (c->x[30] == DRAGOON_HOOK_RETURN && c->ret_depth > floor && c->ret_hooks[c->ret_depth - 1].sp == c->sp) {
        DragoonRetHook h = c->ret_hooks[--c->ret_depth];
        c->x[30] = h.lr;
        popped[n++] = h;
    }
    if (n) c->called = 0;
    orig(c);
    for (u32 i = 0; i < n; i++)
        if (popped[i].post) popped[i].post(c, popped[i].user);
}

void dragoon_last(Cpu *c, GuestFn *orig) {
    u64 at;
    if (c->called && stub_target(orig, &at) == enter_original && at == c->called) {
        c->called = GOES_ON;
        return;
    }
    call_orig_with_hooks(c, orig);
}

void dragoon_wrapped_last(Cpu *c, u64 addr, GuestFn *orig) {
    if (c->called == addr) c->called = GOES_ON;
    else call_orig_with_hooks(c, orig);
}

void dragoon_tail_call(Cpu *c, u64 target) {
    if (c->called) {
        c->pc = target;
        c->called = TAIL_CALL;
        return;
    }
    call_orig_with_hooks(c, dragoon_enter(target));
}

GuestFn *dragoon_wrapper(void (*wrap)(Cpu *, GuestFn *), GuestFn *orig) {
    return stub((void (*)(Cpu *, u64))(void *)wrap, (u64)(uintptr_t)orig);
}

/* ---- reports ------------------------------------------------------------------------------ */
/* (also from a signal handler or about a stopped thread, and with a stack that is not one: takes no lock and does not fault) */
static bool read_there(const void *at, void *out, size_t bytes) {
#ifdef _WIN32
    SIZE_T done;
    return ReadProcessMemory(GetCurrentProcess(), at, out, bytes, &done) && done == bytes;
#else
    struct iovec to = {out, bytes}, from = {(void *)at, bytes};
    return process_vm_readv(getpid(), &to, 1, &from, 1, 0) == (ssize_t)bytes;
#endif
}

int dragoon_frames(u32 thread, u64 *pcs, int max) {
    Cpu *c = current;
#ifdef _WIN32
    if (thread && thread != GetCurrentThreadId()) {
        u32 i = __atomic_load_n(&seen_count, __ATOMIC_RELAXED);
        if (i > sizeof seen / sizeof *seen) i = sizeof seen / sizeof *seen;
        while (i && __atomic_load_n(&seen[i - 1].thread, __ATOMIC_ACQUIRE) != thread) i--;   /* (the last: numbers are used again) */
        if (!i || !read_there(seen[i - 1].current, &c, sizeof c)) return 0;
    }
#else
    (void)thread;
#endif
    u64 x[2], pc, frame[2];
    if (!c || max < 2 || !read_there(&c->x[29], x, sizeof x) || !read_there(&c->pc, &pc, sizeof pc)) return 0;
    int n = 0;
    pcs[n++] = pc;
    if (is_code(x[1]) && x[1] != pc) pcs[n++] = x[1];
    for (u64 fp = x[0]; n < max && !(fp & 7) && read_there(RT_HOST(fp), frame, sizeof frame); fp = frame[0]) {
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
            "(longest %llu us), %llu late by %llu ms, %llu changed, %llu flushes, %llu waiting; entered %llu times, "
            "at most %u deep, %u stubs, weights for %u places\n",
            (unsigned long long)s.regions, (unsigned long long)s.instructions, (unsigned long long)s.code >> 10,
            (unsigned long long)s.tables >> 10, (unsigned long long)s.nanoseconds / 1000000, (unsigned long long)s.longest / 1000,
            (unsigned long long)s.late, (unsigned long long)s.late_nanoseconds / 1000000,
            (unsigned long long)s.changed, (unsigned long long)s.flushes, (unsigned long long)s.waiting, (unsigned long long)s.entered,
            __atomic_load_n(&deepest, __ATOMIC_RELAXED), __atomic_load_n(&stub_count, __ATOMIC_RELAXED), places);
}

static void end_once(void) {
    if (getenv("SSBU_DRAGOON_STATUS")) dragoon_status();   /* (it is part of SSBU_STATUS' reports, too) */
    if (ahead) write_ran();
    if (counts) write_counts();
}

/* (two threads may end the program at once: the second waits, or the first one's file would not be finished) */
void dragoon_end(void) {
    static SRWLOCK lock = SRWLOCK_INIT;
    static bool done;
    AcquireSRWLockExclusive(&lock);
    if (engine && !done) end_once();
    done = true;
    ReleaseSRWLockExclusive(&lock);
}

#ifdef _WIN32
_Noreturn void dragoon_exit(unsigned code) {
    if (!code) dragoon_end();
    ExitProcess(code);
}
#endif

/* Each of the engine's threads: nobody waits for them. */
static void begin(void *) {
#ifdef _WIN32
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_LOWEST);
    one_cache_any();
#else
    setpriority(PRIO_PROCESS, (id_t)gettid(), 10);
    rt_cores_any();
#endif
}

static int flush_ms;

/* (for tests: no code may count on staying where it is. With less time than the code of one exception takes to compile, 15 ms or
 * so, the game hardly gets on) */
static DWORD WINAPI flush_again(void *) {
    for (;;) {
        Sleep((DWORD)flush_ms);
        dragoon_flush(engine);
    }
    return 0;
}

static bool has_avx2(void) {
#ifdef _WIN32
    return IsProcessorFeaturePresent(PF_AVX2_INSTRUCTIONS_AVAILABLE);
#elif defined(__x86_64__)
    /* Check x86-64-v3 (AVX2, BMI1, BMI2, FMA, LZCNT, MOVBE + OS YMM save) directly via CPUID/XGETBV.
     * Avoid __builtin_cpu_supports("x86-64-v3"): Clang emits a read of __cpu_features2[2], which is past
     * the single-word __cpu_features2 in Ubuntu 22.04's libgcc-11-dev sysroot and always reads 0 there. */
    unsigned a = 0, b = 0, c = 0, d = 0;
    __cpuid_count(0, 0, a, b, c, d);
    if (a < 7) return false;
    __cpuid_count(1, 0, a, b, c, d);
    const unsigned leaf1 = (1u << 12) | (1u << 22) | (1u << 27) | (1u << 28); /* FMA, MOVBE, OSXSAVE, AVX */
    if ((c & leaf1) != leaf1) return false;
    unsigned lo = 0, hi = 0;
    __asm__ volatile("xgetbv" : "=a"(lo), "=d"(hi) : "c"(0));
    if ((lo & 6u) != 6u) return false;
    __cpuid_count(7, 0, a, b, c, d);
    const unsigned leaf7 = (1u << 3) | (1u << 5) | (1u << 8); /* BMI1, AVX2, BMI2 */
    if ((b & leaf7) != leaf7) return false;
    __cpuid_count(0x80000000u, 0, a, b, c, d);
    if (a < 0x80000001u) return false;
    __cpuid_count(0x80000001u, 0, a, b, c, d);
    return (c & (1u << 5)) != 0; /* LZCNT */
#else
    return false;
#endif
}

void dragoon_start(const char *dir) {
    if (!has_avx2()) rt_fatal("Dragoon needs a processor with AVX2 (x86-64-v3: AVX2, BMI1, BMI2, FMA, LZCNT, MOVBE).");
    held = table_space(BITS(DRAGOON_CODE_SIZE));
    inlined = table_space(BITS(DRAGOON_CODE_SIZE));
    stubs = (u8 *)VirtualAlloc(NULL, (size_t)STUBS * STUB, MEM_RESERVE, PAGE_NOACCESS);
    if (!stubs) rt_fatal("no executable memory");

    const char *threads = getenv("SSBU_DRAGOON_AHEAD");   /* 0: everything is compiled when it is first run */
    SYSTEM_INFO system;
    GetSystemInfo(&system);
    const u32 cores = system.dwNumberOfProcessors;
    ahead = threads ? (u32)atoi(threads) : cores < 4 ? 1 : cores < 24 ? cores / 2 : 12;
    if (ahead > 64) ahead = 64;
    const char *mb = getenv("SSBU_DRAGOON_MB");   /* for machine code: everything is compiled anew when it is full */
    u64 size = mb && atoi(mb) > 0 ? (u64)atoi(mb) : 1536;
    if (size < 4 * (ahead + 1)) size = 4 * (ahead + 1);   /* (4 MB for each thread that compiles) */
    dragoon_options options = {};
    options.layout = {AT(cycles), AT(deadline), AT(pc), AT(next), AT(stop), AT(table), 0, AT(calls)};
    options.fetch = fetch;
    options.memory = (size < 2047 ? size : 2047) << 20;
    options.threads = ahead;
    /* Nobody here looks at the cycles, so Dragoon need not count them. */
    options.uncounted = true;
    options.begin = begin;
    marks_start();
    engine = dragoon_arm64_new(&options, &registers, marks, DRAGOON_CODE, passes_flags, data);
    if (!engine) rt_fatal("Dragoon did not start");
    dragoon_hook_stop(engine, DRAGOON_HOOK_RETURN, 1);
    ran = dragoon_seen(engine, DRAGOON_CODE, RAN_COUNT);
    snprintf(own_path, sizeof own_path, "%s/ran.bin", dir);
    shipped = read_shipped("dragoon.ran");
    own = read_ran(own_path);
    const char *list = getenv("SSBU_DRAGOON_WEIGHTS");
    weighed = !list || !*list ? read_shipped("dragoon.weights") : strcmp(list, "0") ? read_ran(list) : RanFile{};
    if (weighed.size) weights = dragoon_weights(engine, DRAGOON_CODE, RAN_COUNT);
    if (getenv("SSBU_DRAGOON_PROFILE")) counts = dragoon_profile_counts(engine, DRAGOON_CODE, RAN_COUNT);
    atexit(dragoon_end);
    const char *flush = getenv("SSBU_DRAGOON_FLUSH_MS");
    flush_ms = flush ? atoi(flush) : 0;
    if (flush_ms > 0) CloseHandle(CreateThread(NULL, 0, flush_again, NULL, 0, NULL));
}
