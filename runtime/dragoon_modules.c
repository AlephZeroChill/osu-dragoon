#define _CRT_SECURE_NO_WARNINGS
/* The tables of a module, in place of the g_module.c of a recompiled game: read from the game's own modules, which are its
 * program (dump/exefs: main, subsdk0, sdk) and the NROs it loads later, or, for a modding plugin, from the file that
 * tools/dragoon.py wrote. */
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "dragoon_run.h"
#include "game_dll.h"
#include "host.h"

/* Must match tools/dragoon.py. Everything after the header follows in the order of the counts. */
typedef struct Header {
    char magic[8];
    u64 runtime;   /* rt_dragoon_runtime: which native functions the file was made for */
    u64 base, image_size, text_size, init;
    u32 name, build_id;   /* (in the strings) */
    u32 entries, exports, imports, relocs, replaced, patches, strings;
    u32 pad;
} Header;
typedef struct Export { u64 addr; u32 name, pad; } Export;
typedef struct Import { u32 name, weak; } Import;
typedef struct Reloc { u64 offset; i64 addend; u32 import, pad; } Reloc;
/* `native` takes the function's place. How it gets to the original, if at all: */
enum { NONE = 0, BY_NAME = 2 /* HLE_WRAP_EXPORT: more of them wrap each other, the innermost first */ };
typedef struct Replaced { u32 offset, native, original, pad; } Replaced;


extern int rb_on;   /* (hle_rb_core.c, decided before main) */
GuestFn rt_unwind_jumpto;   /* (hle_unwind.c) */
void hle_wrap__ZN2nn2os13GetSystemTickEv(Cpu *c, GuestFn *orig);
void hle_wrap_nnosGetSystemTick(Cpu *c, GuestFn *orig);

/* The wrappers for rollback netplay (hle_rb_wraps.c), which only call the original while that is off. The game calls some of
 * them hundreds of times a frame. */
static int only_for_rollback(u64 addr) {
    static const u64 ALL[] = {
        0x7103549720, 0x710361d5f0, 0x7103618c80, 0x7103864cb0, 0x7103619630, 0x7103619130, 0x7103632e00, 0x710361ed90,
        0x71035c1980, 0x7103576550, 0x7103576210, 0x7103576970, 0x71035941f0, 0x7103785da0, 0x71036f31b0, 0x71036f32f0,
        0x71036e73b0, 0x71036f79c0, 0x71036194a0, 0x710356dd50, 0x71022df110, 0x71022dec30, 0x71022dc3d0, 0x7101357e20,
        0x7101358ef0, 0x710375f020, 0x7103725030, 0x7102275320, 0x71022756c0, 0x710355baf0,
        0x71016d5e50, 0x71017547f0, 0x7101755160, 0x710015e200, 0x71016cb360};
    for (u32 i = 0; i < sizeof ALL / sizeof *ALL; i++) if (ALL[i] == addr) return 1;
    return 0;
}
/* Some of them work without rollback too: pictures drawn and shown sooner (hle_latency.c: SSBU_DRAW_LATE, SSBU_SAME_PASS;
 * ipc_vi.c: SSBU_VI_DOUBLE). */
static int for_pictures_too(u64 addr) {
    static const u64 THEM[] = {0x7103549720, 0x7103725030, 0x710356dd50, 0x710361d5f0, 0x7103618c80, 0x7103619130, 0x710355baf0,
                               0x7103864cb0, 0x7103619630, 0x7103785da0};
    u32 i = 0;
    while (i < sizeof THEM / sizeof *THEM && THEM[i] != addr) i++;
    if (i == sizeof THEM / sizeof *THEM) return 0;
    const char *late = getenv("SSBU_DRAW_LATE"), *two = getenv("SSBU_VI_DOUBLE"), *same = getenv("SSBU_SAME_PASS");
    return !(late && *late == '0' && two && *two == '0' && same && *same == '0');
}

static RtGameFn *native(const char *name) {
    if (!strcmp(name, "rt_guest_setjmp")) return (RtGameFn *)rt_guest_setjmp;
    for (u32 k = 0; k < rt_game_func_count; k++)
        if (!strcmp(rt_game_funcs[k].name, name)) return rt_game_funcs[k].fn;
    for (u32 k = 0; k < hle_count && !strncmp(name, "hle_", 4); k++)
        if (!strcmp(hle_table[k].name, name + 4)) return (RtGameFn *)hle_table[k].fn;
    return NULL;
}

typedef struct Funcs { RtFunc *at; u32 count, cap; } Funcs;

static void add_func(Funcs *f, u64 addr, GuestFn *fn, int *ok) {
    if (!*ok) return;
    if (f->count >= f->cap) {
        u32 cap = f->cap ? f->cap * 2 : 16;
        RtFunc *p = realloc(f->at, cap * sizeof *p);
        if (!p) { *ok = 0; return; }
        f->at = p;
        f->cap = cap;
    }
    f->at[f->count++] = (RtFunc){addr, fn};
}

/* An HLE_WRAP_EXPORT's wrapper for the function there, around those it has already. */
static void add_wrapper(Funcs *f, u64 addr, RtGameFn *wrap, int *ok) {
    if (wrap == (RtGameFn *)hle_wrap__ZN2nn2os13GetSystemTickEv || wrap == (RtGameFn *)hle_wrap_nnosGetSystemTick) {
        add_func(f, addr, dragoon_tick, ok);
        return;
    }
    u32 i = 0;
    while (i < f->count && f->at[i].addr != addr) i++;
    GuestFn *fn = dragoon_wrapper((void (*)(Cpu *, GuestFn *))wrap, i < f->count ? f->at[i].fn : dragoon_original(addr));
    if (i < f->count) f->at[i].fn = fn;
    else add_func(f, addr, fn, ok);
}

static void *copy_of(FILE *f, size_t size, size_t count, int *ok) {
    void *p = malloc(size * count + 1);
    if (!p || fread(p, size, count, f) != count) *ok = 0;
    return p;
}

const RtModule *dragoon_module(const char *path, char *why, size_t n) {
    FILE *f = fopen(path, "rb");
    if (!f) { snprintf(why, n, "it cannot be opened"); return NULL; }
    Header h;
    if (fread(&h, sizeof h, 1, f) != 1 || memcmp(h.magic, "DRAGOON3", 8)) {
        snprintf(why, n, "it is not a module of this version: run tools/dragoon.py again");
        fclose(f);
        return NULL;
    }
    if (h.runtime != rt_dragoon_runtime) {
        snprintf(why, n, "it was made for other native functions than this program has: run tools/dragoon.py again");
        fclose(f);
        return NULL;
    }
    int ok = 1;
    u32 *entries = copy_of(f, sizeof *entries, h.entries, &ok);
    Export *exports = copy_of(f, sizeof *exports, h.exports, &ok);
    Import *imports = copy_of(f, sizeof *imports, h.imports, &ok);
    Reloc *relocs = copy_of(f, sizeof *relocs, h.relocs, &ok);
    Replaced *replaced = copy_of(f, sizeof *replaced, h.replaced, &ok);
    RtPatch *patches = copy_of(f, sizeof *patches, h.patches, &ok);
    char *strings = copy_of(f, 1, h.strings, &ok);
    fclose(f);
    if (!ok) { snprintf(why, n, "it is cut off"); return NULL; }
    strings[h.strings] = 0;

    RtModule *mod = calloc(1, sizeof *mod);
    Funcs funcs = {0};
    RtSym *syms = calloc(h.exports + 1, sizeof *syms);
    const char **names = calloc(h.imports + 1, sizeof *names);
    u8 *weak = calloc(h.imports + 1, 1);
    RtReloc *rel = calloc(h.relocs + 1, sizeof *rel);
    for (u32 i = 0; i < h.exports; i++) syms[i] = (RtSym){strings + exports[i].name, exports[i].addr};
    for (u32 i = 0; i < h.imports; i++) { names[i] = strings + imports[i].name; weak[i] = (u8)imports[i].weak; }
    for (u32 i = 0; i < h.relocs; i++) rel[i] = (RtReloc){relocs[i].offset, relocs[i].addend, relocs[i].import};
    for (u32 i = 0; i < h.replaced; i++) {
        const u64 addr = h.base + replaced[i].offset;
        RtGameFn *fn = native(strings + replaced[i].native);
        if (!fn) { snprintf(why, n, "this program has no %s: run tools/dragoon.py again", strings + replaced[i].native); return NULL; }
        if (replaced[i].original == BY_NAME) add_wrapper(&funcs, addr, fn, &ok);
        else add_func(&funcs, addr, (GuestFn *)fn, &ok);
    }
    if (!ok) { snprintf(why, n, "out of memory"); return NULL; }
    free(exports); free(imports); free(relocs); free(replaced);
    *mod = (RtModule){strings + h.name, h.base, h.image_size, h.text_size, h.init, funcs.at, funcs.count, syms, h.exports, names, weak, h.imports,
                      rel, h.relocs, strings + h.build_id, entries, h.entries, patches, h.patches};
    return mod;
}

/* ---- the tables, from the game's own module ------------------------------------------------- */
static u16 rd16(const u8 *p) { u16 v; memcpy(&v, p, 2); return v; }
static u32 rd32(const u8 *p) { u32 v; memcpy(&v, p, 4); return v; }
static i32 rd32s(const u8 *p) { i32 v; memcpy(&v, p, 4); return v; }
static u64 rd64(const u8 *p) { u64 v; memcpy(&v, p, 8); return v; }
static i64 rd64s(const u8 *p) { i64 v; memcpy(&v, p, 8); return v; }

typedef struct StrPool { char *data; u32 len, cap; } StrPool;

static u32 pool_add_n(StrPool *p, const char *s, size_t n, int *ok) {
    if (!*ok) return 0;
    if (p->len + n + 1 > p->cap) {
        u32 cap = p->cap ? p->cap * 2 : 4096;
        while (cap < p->len + n + 1) cap *= 2;
        char *d = realloc(p->data, cap);
        if (!d) { *ok = 0; return 0; }
        p->data = d;
        p->cap = cap;
    }
    u32 at = p->len;
    memcpy(p->data + at, s, n);
    p->data[at + n] = 0;
    p->len += (u32)n + 1;
    return at;
}

static u32 pool_add(StrPool *p, const char *s, int *ok) { return pool_add_n(p, s, strlen(s), ok); }

static const char *raw_str(const u8 *raw, u64 end, u64 off) {
    if (off >= end) return NULL;
    const u8 *z = memchr(raw + off, 0, (size_t)(end - off));
    return z ? (const char *)(raw + off) : NULL;
}

static u32 str_hash(const char *s) {
    u32 h = 2166136261u;
    while (*s) h = (h ^ (u8)*s++) * 16777619u;
    return h;
}

static int cmp_u32(const void *a, const void *b) {
    u32 x = *(const u32 *)a, y = *(const u32 *)b;
    return x < y ? -1 : x > y;
}

typedef struct ImpMap { u32 *name_off; u32 *idx; u32 cap, count; } ImpMap;

static u32 imp_intern(ImpMap *map, StrPool *pool, const char *name, u8 weak, u32 **imp_offs, u8 **imp_weak, u32 *imp_cap, int *ok) {
    if (!*ok) return 0;
    if (!map->cap || (map->count + 1) * 2 >= map->cap) {
        u32 ncap = map->cap ? map->cap * 2 : 256;
        u32 *no = calloc(ncap, sizeof *no), *ni = calloc(ncap, sizeof *ni);
        if (!no || !ni) { free(no); free(ni); *ok = 0; return 0; }
        for (u32 i = 0; i < map->cap; i++) {
            if (!map->idx[i]) continue;
            u32 h = str_hash(pool->data + map->name_off[i]) & (ncap - 1);
            while (ni[h]) h = (h + 1) & (ncap - 1);
            no[h] = map->name_off[i];
            ni[h] = map->idx[i];
        }
        free(map->name_off); free(map->idx);
        map->name_off = no; map->idx = ni; map->cap = ncap;
    }
    u32 h = str_hash(name) & (map->cap - 1);
    while (map->idx[h]) {
        if (!strcmp(pool->data + map->name_off[h], name)) return map->idx[h] - 1;
        h = (h + 1) & (map->cap - 1);
    }
    u32 id = map->count++;
    if (id >= *imp_cap) {
        u32 nc = *imp_cap ? *imp_cap * 2 : 256;
        u32 *o = realloc(*imp_offs, nc * sizeof *o);
        u8 *w = realloc(*imp_weak, nc);
        if (!o || !w) { *ok = 0; return 0; }
        *imp_offs = o; *imp_weak = w; *imp_cap = nc;
    }
    u32 off = pool_add(pool, name, ok);
    if (!*ok) return 0;
    (*imp_offs)[id] = off;
    (*imp_weak)[id] = weak;
    map->name_off[h] = off;
    map->idx[h] = id + 1;
    return id;
}

typedef struct Words { u32 *at, count, cap; } Words;

static void add_word(Words *w, u32 v, int *ok) {
    if (!*ok) return;
    if (w->count >= w->cap) {
        u32 nc = w->cap ? w->cap * 2 : 512;
        u32 *p = realloc(w->at, nc * sizeof *p);
        if (!p) { *ok = 0; return; }
        w->at = p; w->cap = nc;
    }
    w->at[w->count++] = v;
}

/* Normalise an NRO's embedded module name as tools/recomp.py:nro_modules() does. */
static void nro_module_name(const u8 *raw, u64 file_end, u32 ro_mem, const char *build_id, char *out, size_t out_n) {
    char tmp[520] = "";
    if ((u64)ro_mem + 8 <= file_end) {
        u32 nlen = rd32(raw + ro_mem + 4);
        if (nlen > 0 && nlen < 0x200 && (u64)ro_mem + 8 + nlen <= file_end) {
            size_t len = nlen < sizeof tmp - 1 ? nlen : sizeof tmp - 1;
            memcpy(tmp, raw + ro_mem + 8, len);
            tmp[len] = 0;
        }
    }
    const char *base = tmp;
    for (const char *p = tmp; *p; p++)
        if (*p == '/' || *p == '\\') base = p + 1;
    const char *dot = strrchr(base, '.');
    size_t stem = (dot && dot > base) ? (size_t)(dot - base) : strlen(base);
    char clean[256];
    size_t k = 0;
    for (size_t i = 0; i < stem && k + 1 < sizeof clean; i++) {
        unsigned char c = (unsigned char)base[i];
        clean[k++] = (isalnum(c) || c == '_') ? (char)tolower(c) : '_';
    }
    clean[k] = 0;
    if (!k) {
        snprintf(out, out_n, "nro_%.8s", build_id);
        for (char *p = out; *p; p++) *p = (char)tolower((unsigned char)*p);
    } else if (!isalpha((unsigned char)clean[0])) {
        snprintf(out, out_n, "nro_%s", clean);
    } else {
        snprintf(out, out_n, "%s", clean);
    }
}

/* The runtime's functions by the game's name for them (hle_<name>, hle_wrap_<name>): the sdk alone has 25,000 names to look up. */
typedef struct Native { const char *name; RtGameFn *fn; int wraps; } Native;
static Native *natives;
static u32 natives_mask;

static int index_natives(void) {
    if (natives) return 1;
    u32 size = 1024;
    while (size < 4 * (hle_count + rt_game_func_count + 4)) size *= 2;
    Native *t = calloc(size, sizeof *t);
    if (!t) return 0;
    static const char *const SETJMP[] = {"setjmp", "_setjmp", "__setjmp", "sigsetjmp"};
    for (u32 i = 0; i < 4 + hle_count + rt_game_func_count; i++) {
        Native one;
        if (i < 4) one = (Native){SETJMP[i], (RtGameFn *)rt_guest_setjmp, 0};
        else if (i < 4 + hle_count) one = (Native){hle_table[i - 4].name, (RtGameFn *)hle_table[i - 4].fn, 0};
        else {
            const RtGameFunc *f = &rt_game_funcs[i - 4 - hle_count];
            if (f->orig || strncmp(f->name, "hle_wrap_", 9)) continue;
            one = (Native){f->name + 9, f->fn, 1};
        }
        u32 h = str_hash(one.name) & (size - 1);
        while (t[h].name && strcmp(t[h].name, one.name)) h = (h + 1) & (size - 1);
        if (!t[h].name) t[h] = one;
    }
    natives_mask = size - 1;
    natives = t;
    return 1;
}

static const Native *native_of(const char *name) {
    for (u32 h = str_hash(name) & natives_mask; natives[h].name; h = (h + 1) & natives_mask)
        if (!strcmp(natives[h].name, name)) return &natives[h];
    return NULL;
}

/* A module laid out as in memory, from its address 0 on: size bytes, then bss. */
typedef struct Image { const u8 *raw; u64 size; u32 text, text_end, bss; const u8 *build_id; } Image;

/* ---- where the functions of the game's program start ----------------------------------------
 * The unwind tables name nearly all of them. The others are hand-written (memcpy, system calls) or the stubs that call
 * another module: found where something calls them, points at them or jumps to them. Only for compiling ahead (dragoon_ahead):
 * one that is missing here is compiled when the game first runs it. */
typedef struct Range { u32 start, end; } Range;
typedef struct Ranges { Range *at; u32 count, cap; } Ranges;

static void add_range(Ranges *r, u32 start, u32 end, int *ok) {
    if (!*ok) return;
    if (r->count >= r->cap) {
        u32 nc = r->cap ? r->cap * 2 : 4096;
        Range *p = realloc(r->at, nc * sizeof *p);
        if (!p) { *ok = 0; return; }
        r->at = p; r->cap = nc;
    }
    r->at[r->count++] = (Range){start, end};
}

static int by_start(const void *a, const void *b) {
    u32 x = ((const Range *)a)->start, y = ((const Range *)b)->start;
    return x < y ? -1 : x > y;
}

/* Whether one of the ranges, which are in order and do not overlap, has this address in it. */
static int in_ranges(const Ranges *r, u32 a) {
    u32 lo = 0, hi = r->count;
    while (lo < hi) {
        u32 mid = lo + (hi - lo) / 2;
        if (r->at[mid].start <= a) lo = mid + 1; else hi = mid;
    }
    return lo && a < r->at[lo - 1].end;
}

static int bit(const u8 *set, u32 i) { return set[i >> 3] >> (i & 7) & 1; }
static void put_bit(u8 *set, u32 i) { set[i >> 3] |= (u8)(1 << (i & 7)); }

/* Where a direct branch (b, b.cond, cbz/cbnz, tbz/tbnz) at pc goes; 0 if not one. */
static int branch_target(u32 w, u32 pc, u32 *out) {
    i32 imm;
    if ((w & 0xFC000000u) == 0x14000000u) imm = (i32)(w << 6) >> 6;
    else if ((w & 0xFF000010u) == 0x54000000u || (w & 0x7E000000u) == 0x34000000u) imm = (i32)((w >> 5) << 13) >> 13;
    else if ((w & 0x7E000000u) == 0x36000000u) imm = (i32)((w >> 5) << 18) >> 18;
    else return 0;
    *out = (u32)((i64)pc + (i64)imm * 4);
    return 1;
}

/* Where a `b` or `bl` at pc goes. */
static u32 jump_target(u32 w, u32 pc) { return pc + (u32)((i32)(w << 6) >> 4); }

/* ---- synthetic DWARF unwind tables for Skyline plugins (port of tools/plugin_eh.py) ---------- */
typedef struct ByteBuf { u8 *data; size_t len, cap; } ByteBuf;

static void bb_put(ByteBuf *b, const void *src, size_t n, int *ok) {
    if (!*ok || !n) return;
    if (b->len + n > b->cap) {
        size_t nc = b->cap ? b->cap * 2 : 4096;
        while (nc < b->len + n) nc *= 2;
        u8 *p = realloc(b->data, nc);
        if (!p) { *ok = 0; return; }
        b->data = p; b->cap = nc;
    }
    memcpy(b->data + b->len, src, n);
    b->len += n;
}
static void bb_u8(ByteBuf *b, u8 v, int *ok) { bb_put(b, &v, 1, ok); }
static void bb_u16(ByteBuf *b, u16 v, int *ok) { bb_put(b, &v, 2, ok); }
static void bb_u32(ByteBuf *b, u32 v, int *ok) { bb_put(b, &v, 4, ok); }
static void bb_i32(ByteBuf *b, i32 v, int *ok) { bb_put(b, &v, 4, ok); }

static void bb_uleb(ByteBuf *b, u64 v, int *ok) {
    do {
        u8 byte = (u8)(v & 0x7F);
        v >>= 7;
        if (v) byte |= 0x80;
        bb_u8(b, byte, ok);
    } while (v && *ok);
}

static void bb_sleb(ByteBuf *b, i64 v, int *ok) {
    for (;;) {
        u8 byte = (u8)(v & 0x7F);
        v >>= 7;
        int done = (v == 0 && !(byte & 0x40)) || (v == -1 && (byte & 0x40));
        bb_u8(b, done ? byte : (u8)(byte | 0x80), ok);
        if (done || !*ok) break;
    }
}

static i32 eh_sx(u32 v, int bits) { return (i32)(v << (32 - bits)) >> (32 - bits); }

/* Store to [sp] in a function prologue (stp x/d or str x/d, offset or pre-index). */
static int eh_stores(u32 w, int regs[2], i32 offs[2], int *nregs, i32 *wb) {
    if (((w >> 27) & 7) == 5 && !((w >> 25) & 1) && !((w >> 22) & 1) && ((w >> 5) & 31) == 31) {
        u32 opc = w >> 30, v = (w >> 26) & 1, mode = (w >> 23) & 3;
        if (!((opc == 2 && v == 0) || (opc == 1 && v == 1)) || (mode != 2 && mode != 3)) return 0;
        i32 imm = eh_sx((w >> 15) & 0x7F, 7) * 8;
        int base = v ? 64 : 0;
        i32 at = (mode == 3) ? 0 : imm;
        regs[0] = base + (int)(w & 31); offs[0] = at;
        regs[1] = base + (int)((w >> 10) & 31); offs[1] = at + 8;
        *nregs = 2; *wb = (mode == 3) ? imm : 0;
        return 1;
    }
    if ((w & 0xFFE00C00u) == 0xF8000C00u && ((w >> 5) & 31) == 31) {
        regs[0] = (int)(w & 31); offs[0] = 0; *nregs = 1; *wb = eh_sx((w >> 12) & 0x1FF, 9); return 1;
    }
    if ((w & 0xFFE00C00u) == 0xFC000C00u && ((w >> 5) & 31) == 31) {
        regs[0] = 64 + (int)(w & 31); offs[0] = 0; *nregs = 1; *wb = eh_sx((w >> 12) & 0x1FF, 9); return 1;
    }
    if ((w & 0xFFC00000u) == 0xF9000000u && ((w >> 5) & 31) == 31) {
        regs[0] = (int)(w & 31); offs[0] = (i32)(((w >> 10) & 0xFFF) * 8); *nregs = 1; *wb = 0; return 1;
    }
    if ((w & 0xFFC00000u) == 0xFD000000u && ((w >> 5) & 31) == 31) {
        regs[0] = 64 + (int)(w & 31); offs[0] = (i32)(((w >> 10) & 0xFFF) * 8); *nregs = 1; *wb = 0; return 1;
    }
    return 0;
}

static void eh_describe(const Image *im, u32 start, u32 size, int depth,
                        u32 *out_prol, int *out_reg, i32 *out_cfa, i32 saved_off[80], u8 saved_has[80]) {
    memset(saved_has, 0, 80);
    i32 sp = 0, fp_at = 0;
    int has_fp = 0;
    u32 end = start, limit = start + (size < 0x200 ? size : 0x200);
    if (limit > im->text_end) limit = im->text_end;
    for (u32 pc = start; pc + 4 <= limit;) {
        u32 w = rd32(im->raw + pc);
        pc += 4;
        int regs[2], nregs = 0;
        i32 offs[2], wb = 0;
        if (eh_stores(w, regs, offs, &nregs, &wb)) {
            if (wb) sp += wb;
            for (int i = 0; i < nregs; i++) {
                int r = regs[i];
                if (((r >= 19 && r <= 30) || (r >= 72 && r <= 79)) && !saved_has[r]) {
                    saved_has[r] = 1;
                    saved_off[r] = sp + offs[i];
                }
            }
            end = pc;
            continue;
        }
        if ((w & 0xFF8003FFu) == 0xD10003FFu) {   /* sub sp, sp, #imm{, lsl 12} */
            sp -= (i32)(((w >> 10) & 0xFFF) << (((w >> 22) & 1) ? 12 : 0));
            end = pc;
            continue;
        }
        if ((w & 0xFF8003FFu) == 0x910003FDu) {   /* add x29, sp, #imm */
            has_fp = 1;
            fp_at = sp + (i32)(((w >> 10) & 0xFFF) << (((w >> 22) & 1) ? 12 : 0));
            end = pc;
            continue;
        }
        if ((w & 0xFC000000u) == 0x94000000u) {   /* bl: outlined prologue helper? */
            i64 t = (i64)(pc - 4) + (i64)eh_sx(w & 0x3FFFFFFu, 26) * 4;
            if (depth == 0 && t >= (i64)im->text && t < (i64)im->text_end) {
                u32 mprol; int mreg; i32 mcfa, moff[80]; u8 mhas[80];
                eh_describe(im, (u32)t, 0x40, 1, &mprol, &mreg, &mcfa, moff, mhas);
                for (int r = 0; r < 80; r++)
                    if (mhas[r] && !saved_has[r]) { saved_has[r] = 1; saved_off[r] = sp + moff[r]; }
            }
            break;
        }
        if ((w & 0x7C000000u) == 0x14000000u || (w & 0xFFFFFC1Fu) == 0xD65F0000u ||
            (w & 0xFFFFFC1Fu) == 0xD61F0000u || (w & 0xFFFFFC1Fu) == 0xD63F0000u)
            break;
    }
    *out_prol = end - start;
    *out_reg = has_fp ? 29 : 31;
    *out_cfa = has_fp ? -fp_at : -sp;
}

static int build_plugin_eh(const Image *im, const Ranges *funcs, u64 mem_end,
                           u64 *eh_at_out, u8 **eh_bytes_out, size_t *eh_len_out, u32 *hdr_size_out) {
    int ok = 1;
    const u64 at = (mem_end + 15) & ~15ull;
    const u32 n = funcs->count;
    const u32 hdr_size = 12 + 8 * n;
    const u64 frame_at = at + (((u64)hdr_size + 15) & ~15ull);

    ByteBuf frame = {0}, cie = {0}, ins = {0};
    /* CIE */
    bb_u32(&cie, 0, &ok);
    bb_u8(&cie, 1, &ok);
    bb_put(&cie, "zR\0", 3, &ok);
    bb_uleb(&cie, 4, &ok);
    bb_sleb(&cie, -8, &ok);
    bb_uleb(&cie, 30, &ok);
    bb_uleb(&cie, 1, &ok);
    bb_u8(&cie, 0x1B, &ok);
    bb_u8(&cie, 0x0C, &ok);
    bb_uleb(&cie, 31, &ok);
    bb_uleb(&cie, 0, &ok);
    while ((cie.len + 4) % 4) bb_u8(&cie, 0, &ok);
    bb_u32(&frame, (u32)cie.len, &ok);
    bb_put(&frame, cie.data, cie.len, &ok);
    free(cie.data);

    u64 *fde_ats = ok ? malloc((size_t)(n + 1) * sizeof *fde_ats) : NULL;
    if (!fde_ats) ok = 0;
    for (u32 i = 0; i < n && ok; i++) {
        const u32 start = funcs->at[i].start, size = funcs->at[i].end - start;
        u32 prol = 0; int reg = 31; i32 cfa = 0, saved_off[80]; u8 saved_has[80];
        eh_describe(im, start, size, 0, &prol, &reg, &cfa, saved_off, saved_has);
        const u64 fde_at = frame_at + frame.len;
        fde_ats[i] = fde_at;
        ins.len = 0;
        const u32 delta = prol / 4;
        if (delta) {
            if (delta < 0x40) bb_u8(&ins, (u8)(0x40 | delta), &ok);
            else if (delta < 0x100) { bb_u8(&ins, 0x02, &ok); bb_u8(&ins, (u8)delta, &ok); }
            else { bb_u8(&ins, 0x03, &ok); bb_u16(&ins, (u16)delta, &ok); }
            bb_u8(&ins, 0x0C, &ok);
            bb_uleb(&ins, (u64)reg, &ok);
            bb_uleb(&ins, (u64)(u32)cfa, &ok);
            for (int r = 0; r < 80; r++) {
                if (!saved_has[r]) continue;
                i32 off = saved_off[r];
                if (off < 0 && (-off % 8) == 0) {
                    if (r < 64) bb_u8(&ins, (u8)(0x80 | r), &ok);
                    else { bb_u8(&ins, 0x05, &ok); bb_uleb(&ins, (u64)r, &ok); }
                    bb_uleb(&ins, (u64)(-off / 8), &ok);
                }
            }
        }
        const size_t head_len = 13;
        while ((head_len + ins.len) % 4) bb_u8(&ins, 0, &ok);
        bb_u32(&frame, (u32)(head_len + ins.len), &ok);
        bb_u32(&frame, (u32)(fde_at + 4 - frame_at), &ok);
        bb_i32(&frame, (i32)((i64)start - (i64)(fde_at + 8)), &ok);
        bb_u32(&frame, size, &ok);
        bb_u8(&frame, 0, &ok);
        bb_put(&frame, ins.data, ins.len, &ok);
    }
    free(ins.data);
    bb_u32(&frame, 0, &ok);   /* terminator */

    ByteBuf out = {0};
    static const u8 HDR_MAGIC[4] = {1, 0x1B, 0x03, 0x3B};
    bb_put(&out, HDR_MAGIC, 4, &ok);
    bb_i32(&out, (i32)((i64)frame_at - (i64)(at + 4)), &ok);
    bb_u32(&out, n, &ok);
    for (u32 i = 0; i < n && ok; i++) {
        bb_i32(&out, (i32)((i64)funcs->at[i].start - (i64)at), &ok);
        bb_i32(&out, (i32)((i64)fde_ats[i] - (i64)at), &ok);
    }
    free(fde_ats);
    while (ok && out.len < (size_t)(frame_at - at)) bb_u8(&out, 0, &ok);
    bb_put(&out, frame.data, frame.len, &ok);
    free(frame.data);
    if (!ok) { free(out.data); return 0; }
    *eh_at_out = at;
    *eh_bytes_out = out.data;
    *eh_len_out = out.len;
    *hdr_size_out = hdr_size;
    return 1;
}

/* The functions that the module's unwind table describes. */
static void described_functions(const Image *im, u64 eh, u64 eh_end, Ranges *out, int *ok) {
    if (eh_end <= eh || eh + 12 > im->size || memcmp(im->raw + eh, "\x01\x1B\x03\x3B", 4)) return;
    const u32 count = rd32(im->raw + eh + 8);
    for (u32 i = 0; i < count && eh + 20 + (u64)i * 8 <= im->size; i++) {
        const u64 fde = eh + (u64)(i64)rd32s(im->raw + eh + 16 + (u64)i * 8);
        if (fde + 16 > im->size) continue;
        const u32 length = rd32(im->raw + fde);
        if (!length || length == 0xFFFFFFFF || !rd32(im->raw + fde + 4)) continue;
        const u64 start = fde + 8 + (u64)(i64)rd32s(im->raw + fde + 8), size = rd32(im->raw + fde + 12);
        if (start >= im->text && start + size <= im->text_end && !(start & 3)) add_range(out, (u32)start, (u32)(start + size), ok);
    }
}

/* named: the functions that the module exports, that its relocations point at, and that its .init_array has.
 * slots: a bit for each 8 bytes of the image that the loader puts an imported function's address in. */
static void every_function(const Image *im, u64 eh, u64 eh_end, const Words *named, const u8 *slots, Words *entries, int *ok) {
    const u32 words = im->text_end >> 2, first = im->text >> 2;
    Ranges ranges = {0};
    Words jumps = {0};
    u8 *found = calloc((words >> 3) + 1, 1);
    if (!found) { *ok = 0; return; }
#define WORD(i) rd32(im->raw + (u64)(i) * 4)
    described_functions(im, eh, eh_end, &ranges, ok);
    u32 last = im->text;
    for (u32 i = 0; i < ranges.count; i++) if (ranges.at[i].end > last) last = ranges.at[i].end;
    /* The stubs, behind the last function of the compiler: adrp x16, slot; ldr x17, [x16, slot]; add x16, x16, slot; br x17 */
    for (u32 i = last >> 2; i + 4 <= words && *ok; i++) {
        const u32 w = WORD(i), load = WORD(i + 1);
        if ((w & 0x9F00001F) != 0x90000010 || (load & 0xFFC003FF) != 0xF9400211 || (WORD(i + 2) & 0xFFC003FF) != 0x91000210 ||
            WORD(i + 3) != 0xD61F0220) continue;
        const i64 page = (i64)(i32)(((w >> 5 & 0x7FFFF) << 2 | (w >> 29 & 3)) << 11) >> 11;
        const u64 slot = (((u64)i * 4) & ~0xFFFull) + (u64)(page << 12) + (load >> 10 & 0xFFF) * 8;
        if (slot + 8 <= im->size && bit(slots, (u32)(slot >> 3))) add_range(&ranges, i * 4, i * 4 + 16, ok);
    }
    for (u32 i = 1; i < ranges.count; i++)
        if (ranges.at[i].start < ranges.at[i - 1].start) { qsort(ranges.at, ranges.count, sizeof *ranges.at, by_start); break; }
    for (u32 i = 0; i < ranges.count; i++) put_bit(found, ranges.at[i].start >> 2);
    for (u32 i = 0; i < named->count; i++) put_bit(found, named->at[i] >> 2);
    for (u32 i = first; i < words && *ok; i++) {
        const u32 w = WORD(i);
        if ((w & 0x7C000000) != 0x14000000) continue;
        const u32 to = jump_target(w, i * 4);
        if (to < im->text || to >= im->text_end) continue;
        if (w >> 31) put_bit(found, to >> 2);
        else { add_word(&jumps, i * 4, ok); add_word(&jumps, to, ok); }
    }
    /* A jump out of a described function to where none is: to a hand-written one. (One inside of those is to a label.) */
    for (u32 i = 0; i + 1 < jumps.count && *ok; i += 2) {
        const u32 to = jumps.at[i + 1];
        if (!bit(found, to >> 2) && in_ranges(&ranges, jumps.at[i]) && !in_ranges(&ranges, to)) put_bit(found, to >> 2);
    }
    /* In order: each of the undescribed ones goes on to the next, and is none if there is only padding. */
    for (u32 i = first, r = 0; i < words && *ok; i++) {
        if (!(i & 7) && !found[i >> 3]) { i += 7; continue; }
        if (!bit(found, i)) continue;
        while (r < ranges.count && ranges.at[r].start < i * 4) r++;
        if (r < ranges.count && ranges.at[r].start == i * 4) { add_word(entries, i * 4, ok); continue; }
        if (r && i * 4 < ranges.at[r - 1].end) continue;   /* (in the middle of one: a pointer to data) */
        u32 end = i + 1;
        while (end < words && !bit(found, end)) end++;
        while (end > i && (WORD(end - 1) == 0 || WORD(end - 1) == 0xD503201F || WORD(end - 1) == 0xE7FFDEFE)) end--;
        if (end > i) add_word(entries, i * 4, ok);
    }
#undef WORD
    free(found);
    free(ranges.at);
    free(jumps.at);
}

static int has_word(const Words *sorted, u32 v) {
    return sorted->count && bsearch(&v, sorted->at, sorted->count, sizeof v, cmp_u32) != NULL;
}

/* What the runtime has in place of functions of 13.0.5's program that are known by their address (HLE_WRAP), and libunwind's
 * jumpto, known by its code: it loads every register from a context, which cannot work as a return of ours. */
static void replaced_by_address(const Image *im, u64 base, u64 next, const char *name, const Words *entries, Funcs *funcs, int *ok) {
    u32 absent = 0;
    for (u32 k = 0; k < rt_game_func_count; k++) {
        const RtGameFunc *f = &rt_game_funcs[k];
        if (!f->orig || f->addr < base || f->addr >= next) continue;
        if (f->addr >= base + im->text_end || !has_word(entries, (u32)(f->addr - base))) { absent++; continue; }
        *f->orig = dragoon_original(f->addr);
        if (!rb_on && only_for_rollback(f->addr) && !for_pictures_too(f->addr)) continue;
        if (!rb_on && f->addr == 0x71038fec40) dragoon_leaf((GuestFn *)f->fn);   /* (one step of the Lua collector) */
        add_func(funcs, f->addr, (GuestFn *)f->fn, ok);
    }
    if (absent) fprintf(stderr, "[boot] %s: %u functions that the runtime wraps are not there\n", name, absent);
    for (u32 i = 0; i < entries->count; i++) {
        const u8 *code = im->raw + entries->at[i];
        if (entries->at[i] + 0x90ull > im->text_end) break;
        const u32 w = rd32(code);
        const int mark = (w & 0xFFFFFF3F) == 0xD503241F;   /* bti: newer ones begin with it */
        if ((mark ? rd32(code + 4) : w) != 0xA9410C02) continue;   /* ldp x2, x3, [x0, #0x10] */
        for (u32 k = 1; k < 0x90 / 4; k++)
            if (rd32(code + k * 4) == 0xF940801E) {   /* ldr x30, [x0, #0x100] */
                add_func(funcs, base + entries->at[i], rt_unwind_jumpto, ok);
                return;
            }
    }
}

typedef struct Patches { RtPatch *at; u32 count, cap; } Patches;

static void add_patch(const Image *im, const char *name, Patches *list, u32 was, RtPatch one, int *ok) {
    if ((one.offset & 3) || one.offset + 4ull > im->text_end || rd32(im->raw + one.offset) != was) {
        fprintf(stderr, "[boot] %s: code patch at %#x left out: not %08x there\n", name, one.offset, was);
        return;
    }
    if (list->count >= list->cap) {
        u32 nc = list->cap ? list->cap * 2 : 32;
        RtPatch *p = realloc(list->at, nc * sizeof *p);
        if (!p) { *ok = 0; return; }
        list->at = p; list->cap = nc;
    }
    list->at[list->count++] = one;
}

/* The program's code patches (tools/recomp.py CODE_PATCHES), and before them this PC's own: <dump>/patches/<module>.txt, a
 * line for each, "<offset or address> <word there> <word instead>". Made from the player's own game (tools/fighter_kinds.py).
 * Up to three words may take the one's place; "switched" at the end leaves it to the switch that the others go by. */
static void code_patches(const Image *im, const char *exefs, const char *name, u64 base, const char *id, Patches *list, int *ok) {
    char path[1200], line[256];
    snprintf(path, sizeof path, "%s/../patches/%s.txt", exefs, name);
    FILE *f = fopen(path, "r");
    while (f && fgets(line, sizeof line, f)) {
        line[strcspn(line, "#\r\n")] = 0;
        u64 v[5];
        u32 k = 0;
        int switched = 0;
        for (char *w = strtok(line, " \t"); w; w = strtok(NULL, " \t")) {
            char *end;
            if (!strcmp(w, "switched")) { switched = 1; continue; }
            if (k == 5) { k = 0; break; }
            v[k++] = strtoull(w, &end, 16);
            if (*end) { k = 0; break; }
        }
        if (k < 3) continue;
        RtPatch one = {(u32)(v[0] >= base ? v[0] - base : v[0]), (u32)switched, k - 2, {0}};
        for (u32 i = 2; i < k; i++) one.words[i - 2] = (u32)v[i];
        add_patch(im, name, list, (u32)v[1], one, ok);
    }
    if (f) fclose(f);
    for (u32 i = 0; i < rt_dragoon_patch_count; i++)
        if (!strcmp(rt_dragoon_patches[i].build_id, id)) add_patch(im, name, list, rt_dragoon_patches[i].was, rt_dragoon_patches[i].patch, ok);
}

/* Where the console's loader has the modules of the game's program, and where the next one begins. */
static const struct { const char *name; u64 base, next; } BOOT[] = {
    {"main", 0x7100000000, 0x7108000000}, {"subsdk0", 0x7108000000, 0x7109000000}, {"sdk", 0x7109000000, 0x7110000000}};

/* Discover all functions of a Skyline plugin (no/sparse .eh_frame) with tail-branch and adr/adrp+add
 * closure (matching tools/recomp.py:functions + tail_entries). Fills `entries` (sorted offsets) and
 * `out_funcs` (sorted [start, end) ranges for build_plugin_eh). */
static void plugin_functions(const Image *im, const Ranges *described, const Words *named, const u8 *slots,
                             Words *entries, Ranges *out_funcs, int *ok) {
    const u32 words = im->text_end >> 2, first = im->text >> 2;
    Ranges fixed = {0};
    Words branches = {0};
    u8 *found = calloc((words >> 3) + 1, 1);
    if (!found) { *ok = 0; return; }
#define WORD(i) rd32(im->raw + (u64)(i) * 4)
    for (u32 i = 0; i < described->count && *ok; i++) add_range(&fixed, described->at[i].start, described->at[i].end, ok);
    /* PLT stubs: adrp x16, slot; ldr x17, [x16, slot]; add x16, x16, slot; br x17 */
    if (slots) {
        for (u32 i = first; i + 4 <= words && *ok; i++) {
            const u32 w = WORD(i), load = WORD(i + 1);
            if ((w & 0x9F00001F) != 0x90000010 || (load & 0xFFC003FF) != 0xF9400211 ||
                (WORD(i + 2) & 0xFFC003FF) != 0x91000210 || WORD(i + 3) != 0xD61F0220) continue;
            const i64 page = (i64)(i32)(((w >> 5 & 0x7FFFF) << 2 | (w >> 29 & 3)) << 11) >> 11;
            const u64 slot = (((u64)i * 4) & ~0xFFFull) + (u64)(page << 12) + (load >> 10 & 0xFFF) * 8;
            if (slot + 8 <= im->size && bit(slots, (u32)(slot >> 3))) add_range(&fixed, i * 4, i * 4 + 16, ok);
        }
    }
    if (fixed.count > 1) qsort(fixed.at, fixed.count, sizeof *fixed.at, by_start);
    for (u32 i = 0; i < fixed.count; i++) put_bit(found, fixed.at[i].start >> 2);
    for (u32 i = 0; i < named->count; i++) put_bit(found, named->at[i] >> 2);

    /* Direct bl targets, direct branches, and adr/adrp+add function pointers. */
    for (u32 i = first; i < words && *ok; i++) {
        const u32 pc = i * 4, w = WORD(i);
        if ((w & 0xFC000000u) == 0x94000000u) {   /* bl */
            u32 to = jump_target(w, pc);
            if (to >= im->text && to < im->text_end) put_bit(found, to >> 2);
            continue;
        }
        u32 bt = 0;
        if (branch_target(w, pc, &bt) && bt >= im->text && bt < im->text_end) {
            add_word(&branches, pc, ok);
            add_word(&branches, bt, ok);
            continue;
        }
        if ((w & 0x1F000000u) == 0x10000000u) {   /* adr or adrp */
            u32 rd = w & 31;
            i32 imm = eh_sx(((w >> 5) & 0x7FFFFu) << 2 | ((w >> 29) & 3u), 21);
            i64 t = -1;
            if (w >> 31) {   /* adrp + add */
                for (u32 q = i + 1; q < words && q < i + 4; q++) {
                    u32 nxt = WORD(q);
                    if ((nxt & 0xFFC003E0u) == (0x91000000u | (rd << 5))) {
                        if (!((nxt >> 22) & 1))
                            t = (i64)(pc & ~0xFFFu) + ((i64)imm << 12) + ((nxt >> 10) & 0xFFFu);
                        break;
                    }
                }
            } else {   /* adr (skip jump-table anchors) */
                i64 cand = (i64)pc + imm;
                if (cand != (i64)pc) {
                    int is_jt = 0;
                    for (u32 q = i + 1; q < words && q < i + 6; q++) {
                        u32 nw = WORD(q);
                        if ((nw & 0xFF200000u) == 0x8B000000u && (((nw >> 5) & 31) == rd || ((nw >> 16) & 31) == rd)) {
                            is_jt = 1;
                            break;
                        }
                    }
                    if (!is_jt) t = cand;
                }
            }
            if (t >= (i64)im->text && t < (i64)im->text_end && !(t & 3)) put_bit(found, (u32)t >> 2);
        }
    }

    /* Tail-branch closure: a branch leaving its stretch goes to another function entry (bounded iterations). */
    Words marks = {0};
    for (int iter = 0; iter < 64 && *ok; iter++) {
        marks.count = 0;
        add_word(&marks, im->text, ok);
        for (u32 i = first; i < words && *ok; i++) {
            if (!(i & 7) && !found[i >> 3]) { i += 7; continue; }
            if (bit(found, i) && i * 4 != im->text) add_word(&marks, i * 4, ok);
        }
        add_word(&marks, im->text_end, ok);
        if (!*ok) break;
        u32 added = 0;
        for (u32 b = 0; b + 1 < branches.count; b += 2) {
            const u32 pc = branches.at[b], t = branches.at[b + 1];
            if (bit(found, t >> 2)) continue;
            u32 lo = 0, hi = marks.count;
            while (lo < hi) {
                u32 mid = lo + (hi - lo) / 2;
                if (marks.at[mid] <= pc) lo = mid + 1; else hi = mid;
            }
            u32 k = lo ? lo - 1 : 0;
            if (k + 1 < marks.count && !(marks.at[k] <= t && t < marks.at[k + 1])) {
                put_bit(found, t >> 2);
                added++;
            }
        }
        if (!added) break;
    }
    free(marks.at);

    /* Emit sorted entries and [start, end) ranges. */
    for (u32 i = first, r = 0; i < words && *ok; i++) {
        if (!(i & 7) && !found[i >> 3]) { i += 7; continue; }
        if (!bit(found, i)) continue;
        while (r < fixed.count && fixed.at[r].start < i * 4) r++;
        if (r < fixed.count && fixed.at[r].start == i * 4) {
            add_word(entries, fixed.at[r].start, ok);
            add_range(out_funcs, fixed.at[r].start, fixed.at[r].end, ok);
            continue;
        }
        if (r && i * 4 < fixed.at[r - 1].end) continue;
        u32 end = i + 1;
        while (end < words && !bit(found, end)) end++;
        if (r < fixed.count && fixed.at[r].start < end * 4) end = fixed.at[r].start >> 2;
        while (end > i && (WORD(end - 1) == 0 || WORD(end - 1) == 0xD503201F || WORD(end - 1) == 0xE7FFDEFE)) end--;
        if (end > i) {
            add_word(entries, i * 4, ok);
            add_range(out_funcs, i * 4, end * 4, ok);
        }
    }
#undef WORD
    free(found);
    free(fixed.at);
    free(branches.at);
}

typedef struct SynthEh { u64 at; u8 *bytes; size_t len; u32 hdr_size; } SynthEh;

/* A module's tables. exefs, next: for one of the game's program, the folder it is from and where the next one begins; else NULL, 0.
 * own_exports: non-zero for standard Skyline plugins (keep their own exports instead of HLE overrides).
 * synth_eh: when non-NULL and the NRO lacks unwind coverage, receives synthesized .eh_frame_hdr + .eh_frame. */
static const RtModule *tables_of(const Image *im, const char *name, u64 base, const char *exefs, u64 next,
                                 int own_exports, SynthEh *synth_eh, char *why, size_t n) {
    if (synth_eh) *synth_eh = (SynthEh){0};
    const u8 *raw = im->raw;
    const u64 file_end = im->size;
    if (file_end < 8 || im->text_end > file_end || im->text > im->text_end || (u64)rd32(raw + 4) + 0x1C > file_end ||
        memcmp(raw + rd32(raw + 4), "MOD0", 4)) {
        snprintf(why, n, "MOD0 header missing");
        return NULL;
    }
    const u32 mod0 = rd32(raw + 4);
    u64 dyn_addr = (u64)((i64)mod0 + rd32s(raw + mod0 + 4));
    u64 bss_end = (u64)((i64)mod0 + rd32s(raw + mod0 + 12));
    u64 eh_start = (u64)((i64)mod0 + rd32s(raw + mod0 + 16));
    u64 eh_end = (u64)((i64)mod0 + rd32s(raw + mod0 + 20));
    u64 image_size = file_end + im->bss;
    if (bss_end > image_size) image_size = bss_end;

    u64 value[28] = {0};   /* (the dynamic section's: the first of each kind) */
    u32 has = 0;
    for (u64 a = dyn_addr; a + 16 <= file_end; a += 16) {
        u64 tag = rd64(raw + a);
        if (!tag) break;
        if (tag < 28 && !(has >> tag & 1)) { value[tag] = rd64(raw + a + 8); has |= 1u << tag; }
    }
    enum { PLTRELSZ = 2, HASH = 4, STRTAB = 5, SYMTAB = 6, RELA = 7, RELASZ = 8, INIT = 12, JMPREL = 23, INIT_ARRAY = 25, INIT_ARRAYSZ = 27 };
    const u64 strtab = value[STRTAB], symtab = value[SYMTAB];
    const int has_symbols = (has >> STRTAB & 1) && (has >> SYMTAB & 1) && symtab < file_end;
    u32 nsyms = 0;
    if ((has >> HASH & 1) && value[HASH] + 8 <= file_end) nsyms = rd32(raw + value[HASH] + 4);
    else if (strtab > symtab) nsyms = (u32)((strtab - symtab) / 24);
    if (!has_symbols) nsyms = 0;
    else if (symtab + (u64)nsyms * 24 > file_end) nsyms = (u32)((file_end - symtab) / 24);

    int ok = index_natives();
    StrPool pool = {0};
    char id_buf[65];
    for (int i = 0; i < 32; i++) snprintf(id_buf + 2 * i, 3, "%02X", im->build_id[i]);
    for (int k = 64; k > 1 && id_buf[k - 1] == '0'; k--) id_buf[k - 1] = 0;
    u32 name_off = pool_add(&pool, name, &ok);
    u32 build_id_off = pool_add(&pool, id_buf, &ok);

    /* Exports, exported functions, and what the runtime has in their place. */
    u32 exp_count = 0, exp_cap = 0;
    Export *exp_tmp = NULL;
    Words named = {0}, entries = {0};
    Funcs funcs = {0};
    Patches patches = {0};
#define IN_TEXT(a) ((a) >= im->text && (a) < im->text_end && !((a) & 3))

    for (u32 i = 0; i < nsyms && ok; i++) {
        const u8 *s = raw + symtab + (u64)i * 24;
        const u32 st_name = rd32(s);
        const u64 st_value = rd64(s + 8);
        if (!st_name || !rd16(s + 6)) continue;
        const char *sname = raw_str(raw, file_end, strtab + st_name);
        if (!sname || !*sname) continue;
        if (exp_count >= exp_cap) {
            u32 nc = exp_cap ? exp_cap * 2 : 128;
            Export *e = realloc(exp_tmp, nc * sizeof *e);
            if (!e) { ok = 0; break; }
            exp_tmp = e; exp_cap = nc;
        }
        exp_tmp[exp_count++] = (Export){base + st_value, pool_add(&pool, sname, &ok), 0};
        if ((s[4] & 0xF) != 2 || !IN_TEXT(st_value)) continue;
        add_word(&named, (u32)st_value, &ok);
        if (own_exports) {
            if (!strcmp(sname, "setjmp") || !strcmp(sname, "_setjmp") || !strcmp(sname, "__setjmp") || !strcmp(sname, "sigsetjmp"))
                add_func(&funcs, base + st_value, (GuestFn *)rt_guest_setjmp, &ok);
        } else {
            const Native *has_native = native_of(sname);
            if (has_native && has_native->wraps) add_wrapper(&funcs, base + st_value, has_native->fn, &ok);
            else if (has_native) add_func(&funcs, base + st_value, (GuestFn *)has_native->fn, &ok);
        }
    }

    /* The relocations with a symbol, and the symbols they name; the others have code that the module points at. */
    ImpMap imp_map = {0};
    u32 *imp_offs = NULL;
    u8 *imp_weak = NULL, *slots = (exefs || synth_eh) ? calloc((size_t)(file_end >> 6) + 1, 1) : NULL;
    u32 imp_cap = 0, rel_count = 0, rel_cap = 0;
    RtReloc *rel = NULL;
    const u64 rtabs[2] = {value[RELA], value[JMPREL]}, rsizes[2] = {value[RELASZ], value[PLTRELSZ]};
    if ((exefs || synth_eh) && !slots) ok = 0;
    for (int t = 0; t < 2 && ok; t++) {
        if (!(has >> (t ? JMPREL : RELA) & 1) || !rsizes[t] || rtabs[t] + rsizes[t] > file_end) continue;
        for (u64 o = rtabs[t]; o + 24 <= rtabs[t] + rsizes[t] && ok; o += 24) {
            u64 off = rd64(raw + o), info = rd64(raw + o + 8);
            i64 addend = rd64s(raw + o + 16);
            u32 typ = (u32)info, sym = (u32)(info >> 32);
            if (typ == 1027) {
                if (IN_TEXT((u64)addend)) add_word(&named, (u32)addend, &ok);
                continue;
            }
            if (typ == 1026 && slots && off + 8 <= file_end) put_bit(slots, (u32)(off >> 3));
            if (sym >= nsyms) continue;
            const u8 *s = raw + symtab + (u64)sym * 24;
            u32 st_name = rd32(s);
            u8 st_info = s[4];
            const char *sname = st_name ? raw_str(raw, file_end, strtab + st_name) : "";
            if (!sname) sname = "";
            u32 imp = imp_intern(&imp_map, &pool, sname, (u8)((st_info >> 4) == 2), &imp_offs, &imp_weak, &imp_cap, &ok);
            if (!ok) break;
            if (rel_count >= rel_cap) {
                u32 nc = rel_cap ? rel_cap * 2 : 256;
                RtReloc *nr = realloc(rel, nc * sizeof *nr);
                if (!nr) { ok = 0; break; }
                rel = nr; rel_cap = nc;
            }
            rel[rel_count++] = (RtReloc){off, addend, imp};
        }
    }
    free(imp_map.name_off);
    free(imp_map.idx);

    if (exefs) {
        for (u64 a = value[INIT_ARRAY]; a + 8 <= value[INIT_ARRAY] + value[INIT_ARRAYSZ] && a + 8 <= file_end; a += 8)
            if (rd64(raw + a) && IN_TEXT(rd64(raw + a))) add_word(&named, (u32)rd64(raw + a), &ok);   /* (0: its relocation has been seen) */
        if (ok) every_function(im, eh_start, eh_end, &named, slots, &entries, &ok);
        if (ok) replaced_by_address(im, base, next, name, &entries, &funcs, &ok);
        if (ok) code_patches(im, exefs, name, base, id_buf, &patches, &ok);
        free(named.at);
    } else {
        for (u64 a = value[INIT_ARRAY]; a + 8 <= value[INIT_ARRAY] + value[INIT_ARRAYSZ] && a + 8 <= file_end; a += 8)
            if (rd64(raw + a) && IN_TEXT(rd64(raw + a))) add_word(&named, (u32)rd64(raw + a), &ok);
        if ((has >> INIT & 1) && IN_TEXT(value[INIT])) add_word(&named, (u32)value[INIT], &ok);
        Ranges described = {0};
        described_functions(im, eh_start, eh_end, &described, &ok);
        u64 eh_covered = 0;
        for (u32 i = 0; i < described.count; i++) eh_covered += described.at[i].end - described.at[i].start;
        if (synth_eh && ok && eh_covered * 4 < (u64)(im->text_end - im->text)) {
            Ranges pfuncs = {0};
            plugin_functions(im, &described, &named, slots, &entries, &pfuncs, &ok);
            free(named.at);
            if (ok && pfuncs.count > 0) {
                if (build_plugin_eh(im, &pfuncs, image_size, &synth_eh->at, &synth_eh->bytes, &synth_eh->len, &synth_eh->hdr_size))
                    image_size = synth_eh->at + synth_eh->len;
                else
                    ok = 0;
            }
            free(pfuncs.at);
        } else {
            entries = named;
            for (u32 i = 0; i < described.count; i++) add_word(&entries, described.at[i].start, &ok);
            if (ok && entries.count > 1) {
                qsort(entries.at, entries.count, sizeof *entries.at, cmp_u32);
                u32 u = 1;
                for (u32 i = 1; i < entries.count; i++) if (entries.at[i] != entries.at[u - 1]) entries.at[u++] = entries.at[i];
                entries.count = u;
            }
        }
        free(described.at);
    }
#undef IN_TEXT
    free(slots);

    u32 imp_count = imp_map.count;
    RtModule *mod = ok ? calloc(1, sizeof *mod) : NULL;
    RtSym *syms = ok ? calloc(exp_count + 1, sizeof *syms) : NULL;
    const char **names = ok ? calloc(imp_count + 1, sizeof *names) : NULL;
    u8 *weak = ok ? calloc(imp_count + 1, 1) : NULL;
    if (!ok || !mod || !syms || !names || !weak) {
        free(pool.data); free(exp_tmp); free(entries.at); free(funcs.at); free(patches.at); free(imp_offs); free(imp_weak); free(rel);
        free(mod); free(syms); free(names); free(weak);
        if (synth_eh) { free(synth_eh->bytes); *synth_eh = (SynthEh){0}; }
        snprintf(why, n, "out of memory");
        return NULL;
    }
    for (u32 i = 0; i < exp_count; i++) syms[i] = (RtSym){pool.data + exp_tmp[i].name, exp_tmp[i].addr};
    for (u32 i = 0; i < imp_count; i++) { names[i] = pool.data + imp_offs[i]; weak[i] = imp_weak[i]; }
    free(exp_tmp); free(imp_offs); free(imp_weak);

    *mod = (RtModule){pool.data + name_off, base, image_size, im->text_end, base + value[INIT],
                      funcs.at, funcs.count, syms, exp_count, names, weak, imp_count, rel, rel_count,
                      pool.data + build_id_off, entries.at, entries.count, patches.at, patches.count};
    return mod;
}

const RtModule *dragoon_nro_load(const u8 *raw, u64 raw_size, u64 base, const char *name_override, int own_exports,
                                 u8 **image_out, u64 *image_size_out, char *why, size_t n) {
    if (!raw || raw_size < 0x80 || memcmp(raw + 0x10, "NRO0", 4)) {
        snprintf(why, n, "not an NRO0 image");
        return NULL;
    }
    const u32 nro_size = rd32(raw + 0x18), ro_mem = rd32(raw + 0x28);
    const u64 text_end = (u64)rd32(raw + 0x20) + rd32(raw + 0x24), file_end = (u64)rd32(raw + 0x30) + rd32(raw + 0x34);
    if (nro_size < 0x80 || nro_size > raw_size || file_end > raw_size || text_end > file_end || (u64)ro_mem + rd32(raw + 0x2C) > file_end) {
        snprintf(why, n, "NRO segment bounds exceed image size");
        return NULL;
    }
    char id_buf[9], name_buf[280];
    snprintf(id_buf, sizeof id_buf, "%02x%02x%02x%02x", raw[0x40], raw[0x41], raw[0x42], raw[0x43]);
    nro_module_name(raw, file_end, ro_mem, id_buf, name_buf, sizeof name_buf);
    const char *use_name = (name_override && *name_override) ? name_override : name_buf;
    SynthEh eh = {0};
    const RtModule *mod = tables_of(&(Image){raw, file_end, rd32(raw + 0x20), (u32)text_end, rd32(raw + 0x38), raw + 0x40},
                                    use_name, base, NULL, 0, own_exports, image_out ? &eh : NULL, why, n);
    if (!mod) return NULL;
    if (image_out) {
        u64 out_sz = eh.bytes ? (eh.at + eh.len) : file_end;
        u8 *out = calloc(1, (size_t)out_sz + 16);
        if (!out) {
            free(eh.bytes);
            snprintf(why, n, "out of memory");
            return NULL;
        }
        memcpy(out, raw, (size_t)file_end);
        /* Patch Smashline template module name if overridden (tools/skyline.py:with_module_name). */
        if (name_override && *name_override && (!strcmp(name_buf, "smashline_test") || !strncmp(name_buf, "smashline_test_", 15))) {
            u64 start = (u64)ro_mem + 8;
            u32 old_len = start <= file_end ? rd32(out + start - 4) : 0;
            if (old_len > 0 && old_len <= 0x200 && start + old_len <= file_end) {
                u32 new_len = (u32)strlen(name_override);
                if (new_len > old_len) new_len = old_len;
                memcpy(out + ro_mem + 4, &new_len, 4);
                memcpy(out + start, name_override, new_len);
                memset(out + start + new_len, 0, old_len - new_len);
            }
        }
        if (eh.bytes) {
            memcpy(out + eh.at, eh.bytes, eh.len);
            u32 mod0 = rd32(out + 4);
            i32 rel_start = (i32)((i64)eh.at - (i64)mod0);
            i32 rel_end = (i32)((i64)(eh.at + eh.hdr_size) - (i64)mod0);
            memcpy(out + mod0 + 0x10, &rel_start, 4);
            memcpy(out + mod0 + 0x14, &rel_end, 4);
            free(eh.bytes);
        }
        *image_out = out;
        if (image_size_out) *image_size_out = out_sz;
    }
    return mod;
}

const RtModule *dragoon_nro_from_file(const char *path, u64 base, const char *name_override, int own_exports,
                                      u8 **image_out, u64 *image_size_out, char *why, size_t n) {
    FILE *f = fopen(path, "rb");
    if (!f) { snprintf(why, n, "cannot open %s", path); return NULL; }
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    rewind(f);
    if (sz < 0x80 || sz > 0x20000000L) { fclose(f); snprintf(why, n, "invalid NRO size"); return NULL; }
    u8 *raw = malloc((size_t)sz);
    if (!raw || fread(raw, 1, (size_t)sz, f) != (size_t)sz) {
        free(raw); fclose(f); snprintf(why, n, "cannot read %s", path); return NULL;
    }
    fclose(f);
    const RtModule *mod = dragoon_nro_load(raw, (u64)sz, base, name_override, own_exports, image_out, image_size_out, why, n);
    free(raw);
    return mod;
}

const RtModule *dragoon_nro_from_memory(const u8 *raw, u64 raw_size, u64 base, char *why, size_t n) {
    return dragoon_nro_load(raw, raw_size, base, NULL, 0, NULL, NULL, why, n);
}

/* ---- the game's program (dump/exefs) --------------------------------------------------------- */
/* An LZ4 block. 0 if it does not give exactly `size` bytes. */
static int unpack_lz4(const u8 *in, size_t packed, u8 *out, size_t size) {
    const u8 *end = in + packed;
    u8 *to = out, *stop = out + size;
    while (in < end) {
        const u32 token = *in++;
        size_t literal = token >> 4, match = token & 15;
        if (literal == 15) { u8 more; do { if (in == end) return 0; literal += more = *in++; } while (more == 255); }
        if (literal > (size_t)(end - in) || literal > (size_t)(stop - to)) return 0;
        memcpy(to, in, literal);
        to += literal;
        in += literal;
        if (in == end) break;
        if (end - in < 2) return 0;
        const size_t back = rd16(in);
        in += 2;
        if (match == 15) { u8 more; do { if (in == end) return 0; match += more = *in++; } while (more == 255); }
        match += 4;
        if (!back || back > (size_t)(to - out) || match > (size_t)(stop - to)) return 0;
        if (back >= 16 && match + 16 <= (size_t)(stop - to)) {   /* (nearly all) */
            for (size_t i = 0; i < match; i += 16) memcpy(to + i, to + i - back, 16);
        } else for (size_t i = 0; i < match; i++) to[i] = to[i - back];
        to += match;
    }
    return to == stop;
}

const RtModule *dragoon_boot_module(const char *exefs, u32 index, u8 **image, u64 *image_size, char *why, size_t n) {
    const char *name = BOOT[index].name;
    char path[1200];
    snprintf(path, sizeof path, "%s/%s", exefs, name);
    FILE *f = fopen(path, "rb");
    if (!f) { snprintf(why, n, "it is not there"); return NULL; }
    fseek(f, 0, SEEK_END);
    const long size = ftell(f);
    rewind(f);
    u8 *file = size >= 0x100 ? malloc((size_t)size) : NULL, *out = NULL;
    const RtModule *mod = NULL;
    snprintf(why, n, "it cannot be read, or is not a program of the game");
    if (!file || fread(file, 1, (size_t)size, f) != (size_t)size || memcmp(file, "NSO0", 4)) goto done;
    /* the code, the read-only data and the data: where each is in the file and in memory, and how big */
    u64 end = 0;
    for (u32 i = 0; i < 3; i++) {
        const u8 *seg = file + 0x10 + i * 0x10;
        if ((u64)rd32(seg) + rd32(file + 0x60 + i * 4) > (u64)size || rd32(seg + 4) < end) goto done;
        end = (u64)rd32(seg + 4) + rd32(seg + 8);
    }
    if (end > 0x40000000) goto done;
    if (!(out = calloc(1, (size_t)end + 16))) { snprintf(why, n, "out of memory"); goto done; }
    for (u32 i = 0; i < 3; i++) {
        const u8 *seg = file + 0x10 + i * 0x10;
        const u32 packed = rd32(file + 0x60 + i * 4), whole = rd32(seg + 8);
        if (rd32(file + 0xC) >> i & 1) { if (!unpack_lz4(file + rd32(seg), packed, out + rd32(seg + 4), whole)) goto done; }
        else if (packed != whole) goto done;
        else memcpy(out + rd32(seg + 4), file + rd32(seg), whole);
    }
    mod = tables_of(&(Image){out, end, rd32(file + 0x14), rd32(file + 0x14) + rd32(file + 0x18), rd32(file + 0x3C), file + 0x40},
                    name, BOOT[index].base, exefs, BOOT[index].next, 0, NULL, why, n);
done:
    fclose(f);
    free(file);
    if (!mod) { free(out); return NULL; }
    *image = out;
    *image_size = end;
    return mod;
}
