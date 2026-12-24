#define _CRT_SECURE_NO_WARNINGS
/* The tables of a module from its file (tools/dragoon.py writes it), or directly from an NRO image in memory,
 * in place of the g_module.c of a recompiled game. */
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
enum { NONE = 0, BY_ADDRESS = 1 /* HLE_WRAP */, BY_NAME = 2 /* HLE_WRAP_EXPORT: more of them wrap each other, the innermost first */ };
typedef struct Replaced { u32 offset, native, original, pad; } Replaced;

extern const u64 rt_dragoon_runtime;   /* (tools/dragoon.py, compiled in) */

extern int rb_on;   /* (hle_rb_core.c, decided before main) */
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
/* Some of them work without rollback too: pictures drawn and shown sooner (hle_latency.c: SSBU_DRAW_LATE; ipc_vi.c: SSBU_VI_DOUBLE). */
static int for_pictures_too(u64 addr) {
    static const u64 THEM[] = {0x7103549720, 0x7103725030, 0x710356dd50, 0x710361d5f0, 0x7103618c80, 0x7103619130, 0x710355baf0};
    u32 i = 0;
    while (i < sizeof THEM / sizeof *THEM && THEM[i] != addr) i++;
    if (i == sizeof THEM / sizeof *THEM) return 0;
    const char *late = getenv("SSBU_DRAW_LATE"), *two = getenv("SSBU_VI_DOUBLE");
    return !(late && *late == '0' && two && *two == '0');
}

static RtGameFn *native(const char *name, const RtGameFunc **row) {
    *row = NULL;
    if (!strcmp(name, "rt_guest_setjmp")) return (RtGameFn *)rt_guest_setjmp;
    for (u32 k = 0; k < rt_game_func_count; k++)
        if (!strcmp(rt_game_funcs[k].name, name)) { *row = &rt_game_funcs[k]; return rt_game_funcs[k].fn; }
    for (u32 k = 0; k < hle_count && !strncmp(name, "hle_", 4); k++)
        if (!strcmp(hle_table[k].name, name + 4)) return (RtGameFn *)hle_table[k].fn;
    return NULL;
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
    RtFunc *funcs = calloc(h.replaced + 1, sizeof *funcs);
    RtSym *syms = calloc(h.exports + 1, sizeof *syms);
    const char **names = calloc(h.imports + 1, sizeof *names);
    u8 *weak = calloc(h.imports + 1, 1);
    RtReloc *rel = calloc(h.relocs + 1, sizeof *rel);
    for (u32 i = 0; i < h.exports; i++) syms[i] = (RtSym){strings + exports[i].name, exports[i].addr};
    for (u32 i = 0; i < h.imports; i++) { names[i] = strings + imports[i].name; weak[i] = (u8)imports[i].weak; }
    for (u32 i = 0; i < h.relocs; i++) rel[i] = (RtReloc){relocs[i].offset, relocs[i].addend, relocs[i].import};
    u32 count = 0;
    for (u32 i = 0; i < h.replaced; i++) {
        const u64 addr = h.base + replaced[i].offset;
        const RtGameFunc *row;
        RtGameFn *fn = native(strings + replaced[i].native, &row);
        if (!fn) { snprintf(why, n, "this program has no %s: run tools/dragoon.py again", strings + replaced[i].native); return NULL; }
        if (replaced[i].original == BY_ADDRESS) {
            *row->orig = dragoon_original(addr);
            if (!rb_on && only_for_rollback(addr) && !for_pictures_too(addr)) continue;
            if (!rb_on && addr == 0x71038fec40) dragoon_leaf((GuestFn *)fn);   /* (one step of the Lua collector) */
        }
        if (fn == (RtGameFn *)hle_wrap__ZN2nn2os13GetSystemTickEv || fn == (RtGameFn *)hle_wrap_nnosGetSystemTick) {
            funcs[count++] = (RtFunc){addr, dragoon_tick};
            continue;
        }
        if (replaced[i].original != BY_NAME) { funcs[count++] = (RtFunc){addr, (GuestFn *)fn}; continue; }
        int again = count && funcs[count - 1].addr == addr;
        GuestFn *orig = again ? funcs[--count].fn : dragoon_original(addr);
        funcs[count++] = (RtFunc){addr, dragoon_wrapper((void (*)(Cpu *, GuestFn *))fn, orig)};
    }
    free(exports); free(imports); free(relocs); free(replaced);
    *mod = (RtModule){strings + h.name, h.base, h.image_size, h.text_size, h.init, funcs, count, syms, h.exports, names, weak, h.imports,
                      rel, h.relocs, strings + h.build_id, entries, h.entries, patches, h.patches};
    return mod;
}

/* ---- parsing an NRO directly from guest memory (for nn::ro::LoadModule without pre-extracting NROs) ---- */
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

static void add_entry(u32 **entries, u32 *count, u32 *cap, u32 v, int *ok) {
    if (!*ok) return;
    if (*count >= *cap) {
        u32 nc = *cap ? *cap * 2 : 512;
        u32 *p = realloc(*entries, nc * sizeof *p);
        if (!p) { *ok = 0; return; }
        *entries = p; *cap = nc;
    }
    (*entries)[(*count)++] = v;
}

static void add_func(RtFunc **funcs, u32 *count, u32 *cap, u64 addr, GuestFn *fn, int *ok) {
    if (!*ok) return;
    if (*count >= *cap) {
        u32 nc = *cap ? *cap * 2 : 16;
        RtFunc *p = realloc(*funcs, nc * sizeof *p);
        if (!p) { *ok = 0; return; }
        *funcs = p; *cap = nc;
    }
    (*funcs)[(*count)++] = (RtFunc){addr, fn};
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

const RtModule *dragoon_nro_from_memory(const u8 *raw, u64 raw_size, u64 base, char *why, size_t n) {
    if (!raw || raw_size < 0x80 || memcmp(raw + 0x10, "NRO0", 4)) {
        snprintf(why, n, "not an NRO0 image");
        return NULL;
    }
    u32 nro_size = rd32(raw + 0x18);
    u32 text_mem = rd32(raw + 0x20), text_sz = rd32(raw + 0x24);
    u32 ro_mem = rd32(raw + 0x28), ro_sz = rd32(raw + 0x2C);
    u32 data_mem = rd32(raw + 0x30), data_sz = rd32(raw + 0x34);
    u32 bss_size = rd32(raw + 0x38);
    u64 text_end = (u64)text_mem + text_sz;
    u64 file_end = (u64)data_mem + data_sz;
    if (nro_size < 0x80 || nro_size > raw_size || file_end > raw_size || text_end > file_end || (u64)ro_mem + ro_sz > file_end) {
        snprintf(why, n, "NRO segment bounds exceed image size");
        return NULL;
    }
    u32 mod0 = rd32(raw + 4);
    if ((u64)mod0 + 0x1C > file_end || memcmp(raw + mod0, "MOD0", 4)) {
        snprintf(why, n, "MOD0 header missing");
        return NULL;
    }
    u64 dyn_addr = (u64)((i64)mod0 + rd32s(raw + mod0 + 4));
    u64 bss_end = (u64)((i64)mod0 + rd32s(raw + mod0 + 12));
    u64 eh_start = (u64)((i64)mod0 + rd32s(raw + mod0 + 16));
    u64 eh_end = (u64)((i64)mod0 + rd32s(raw + mod0 + 20));
    u64 image_size = file_end + bss_size;
    if (bss_end > image_size) image_size = bss_end;

    u64 hash_off = 0, strtab = 0, symtab = 0, rela = 0, relasz = 0, jmprel = 0, pltrelsz = 0, init_off = 0;
    int has_hash = 0, has_strtab = 0, has_symtab = 0, has_rela = 0, has_jmprel = 0, has_init = 0;
    for (u64 a = dyn_addr; a + 16 <= file_end; a += 16) {
        u64 tag = rd64(raw + a), val = rd64(raw + a + 8);
        if (!tag) break;
        switch (tag) {
        case 2: if (!pltrelsz) pltrelsz = val; break;
        case 4: if (!has_hash) { hash_off = val; has_hash = 1; } break;
        case 5: if (!has_strtab) { strtab = val; has_strtab = 1; } break;
        case 6: if (!has_symtab) { symtab = val; has_symtab = 1; } break;
        case 7: if (!has_rela) { rela = val; has_rela = 1; } break;
        case 8: if (!relasz) relasz = val; break;
        case 12: if (!has_init) { init_off = val; has_init = 1; } break;
        case 23: if (!has_jmprel) { jmprel = val; has_jmprel = 1; } break;
        }
    }

    u32 nsyms = 0;
    if (has_hash && hash_off + 8 <= file_end) nsyms = rd32(raw + hash_off + 4);
    else if (has_symtab && has_strtab && strtab > symtab) nsyms = (u32)((strtab - symtab) / 24);
    if (!has_symtab || !has_strtab || symtab >= file_end) nsyms = 0;
    else if (symtab + (u64)nsyms * 24 > file_end) nsyms = (u32)((file_end - symtab) / 24);

    int ok = 1;
    StrPool pool = {0};
    char id_buf[65], name_buf[280];
    for (int i = 0; i < 32; i++) snprintf(id_buf + 2 * i, 3, "%02X", raw[0x40 + i]);
    for (int k = 64; k > 1 && id_buf[k - 1] == '0'; k--) id_buf[k - 1] = 0;
    nro_module_name(raw, file_end, ro_mem, id_buf, name_buf, sizeof name_buf);
    u32 name_off = pool_add(&pool, name_buf, &ok);
    u32 build_id_off = pool_add(&pool, id_buf, &ok);

    /* Exports, exported function entries, and native replacements / HLE_WRAP_EXPORT wrappers. */
    u32 exp_count = 0, exp_cap = 0, entry_count = 0, entry_cap = 0, func_count = 0, func_cap = 0;
    Export *exp_tmp = NULL;
    u32 *entries = NULL;
    RtFunc *funcs = NULL;

    for (u32 i = 0; i < nsyms && ok; i++) {
        const u8 *s = raw + symtab + (u64)i * 24;
        u32 st_name = rd32(s);
        u8 st_info = s[4];
        u16 st_shndx = rd16(s + 6);
        u64 st_value = rd64(s + 8);
        if (!st_name || !st_shndx) continue;
        const char *sname = raw_str(raw, file_end, strtab + st_name);
        if (!sname || !*sname) continue;
        if (exp_count >= exp_cap) {
            u32 nc = exp_cap ? exp_cap * 2 : 128;
            Export *e = realloc(exp_tmp, nc * sizeof *e);
            if (!e) { ok = 0; break; }
            exp_tmp = e; exp_cap = nc;
        }
        exp_tmp[exp_count++] = (Export){base + st_value, pool_add(&pool, sname, &ok), 0};
        if ((st_info & 0xF) == 2 && st_value >= text_mem && st_value < text_end && !(st_value & 3)) {
            add_entry(&entries, &entry_count, &entry_cap, (u32)st_value, &ok);
            u64 addr = base + st_value;
            if (!strcmp(sname, "setjmp") || !strcmp(sname, "_setjmp") || !strcmp(sname, "sigsetjmp")) {
                add_func(&funcs, &func_count, &func_cap, addr, rt_guest_setjmp, &ok);
            } else {
                GuestFn *hle_fn = NULL;
                for (u32 k = 0; k < hle_count; k++)
                    if (!strcmp(hle_table[k].name, sname)) { hle_fn = hle_table[k].fn; break; }
                if (hle_fn) {
                    add_func(&funcs, &func_count, &func_cap, addr, hle_fn, &ok);
                } else {
                    char wname[512];
                    int wn = snprintf(wname, sizeof wname, "hle_wrap_%s", sname);
                    if (wn > 0 && (size_t)wn < sizeof wname) {
                        for (u32 k = 0; k < rt_game_func_count; k++) {
                            if (rt_game_funcs[k].orig || strcmp(rt_game_funcs[k].name, wname)) continue;
                            RtGameFn *wfn = rt_game_funcs[k].fn;
                            if (wfn == (RtGameFn *)hle_wrap__ZN2nn2os13GetSystemTickEv || wfn == (RtGameFn *)hle_wrap_nnosGetSystemTick) {
                                add_func(&funcs, &func_count, &func_cap, addr, dragoon_tick, &ok);
                            } else {
                                int existing = -1;
                                for (u32 f = 0; f < func_count; f++) if (funcs[f].addr == addr) { existing = (int)f; break; }
                                GuestFn *orig = existing >= 0 ? funcs[existing].fn : dragoon_original(addr);
                                GuestFn *wrapped = dragoon_wrapper((void (*)(Cpu *, GuestFn *))wfn, orig);
                                if (existing >= 0) funcs[existing].fn = wrapped;
                                else add_func(&funcs, &func_count, &func_cap, addr, wrapped, &ok);
                            }
                            break;
                        }
                    }
                }
            }
        }
    }

    /* Non-RELATIVE relocations and imports; RELATIVE code targets into entries. */
    ImpMap imp_map = {0};
    u32 *imp_offs = NULL;
    u8 *imp_weak = NULL;
    u32 imp_cap = 0, rel_count = 0, rel_cap = 0;
    RtReloc *rel = NULL;
    const u64 rtabs[2] = {rela, jmprel}, rsizes[2] = {relasz, pltrelsz};
    const int rhas[2] = {has_rela, has_jmprel};
    for (int t = 0; t < 2 && ok; t++) {
        if (!rhas[t] || !rsizes[t] || rtabs[t] + rsizes[t] > file_end) continue;
        for (u64 o = rtabs[t]; o + 24 <= rtabs[t] + rsizes[t] && ok; o += 24) {
            u64 off = rd64(raw + o), info = rd64(raw + o + 8);
            i64 addend = rd64s(raw + o + 16);
            u32 typ = (u32)info, sym = (u32)(info >> 32);
            if (typ == 1027) {
                if ((u64)addend >= text_mem && (u64)addend < text_end && !((u64)addend & 3))
                    add_entry(&entries, &entry_count, &entry_cap, (u32)addend, &ok);
                continue;
            }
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

    /* .eh_frame_hdr function entries (for dragoon_ahead and rt_is_function). */
    if (ok && eh_end > eh_start && eh_start + 12 <= file_end
        && raw[eh_start] == 1 && raw[eh_start + 1] == 0x1B && raw[eh_start + 2] == 0x03 && raw[eh_start + 3] == 0x3B) {
        u32 count = rd32(raw + eh_start + 8);
        for (u32 i = 0; i < count && eh_start + 12 + (u64)i * 8 + 8 <= file_end && ok; i++) {
            i32 loc = rd32s(raw + eh_start + 12 + (u64)i * 8);
            u64 addr = (u64)((i64)eh_start + loc);
            if (addr >= text_mem && addr < text_end && !(addr & 3))
                add_entry(&entries, &entry_count, &entry_cap, (u32)addr, &ok);
        }
    }
    if (ok && has_init && init_off >= text_mem && init_off < text_end && !(init_off & 3))
        add_entry(&entries, &entry_count, &entry_cap, (u32)init_off, &ok);
    if (ok && entry_count > 1) {
        qsort(entries, entry_count, sizeof *entries, cmp_u32);
        u32 u = 1;
        for (u32 i = 1; i < entry_count; i++) if (entries[i] != entries[u - 1]) entries[u++] = entries[i];
        entry_count = u;
    }

    u32 imp_count = imp_map.count;
    RtModule *mod = ok ? calloc(1, sizeof *mod) : NULL;
    RtSym *syms = ok ? calloc(exp_count + 1, sizeof *syms) : NULL;
    const char **names = ok ? calloc(imp_count + 1, sizeof *names) : NULL;
    u8 *weak = ok ? calloc(imp_count + 1, 1) : NULL;
    if (!ok || !mod || !syms || !names || !weak) {
        free(pool.data); free(exp_tmp); free(entries); free(funcs); free(imp_offs); free(imp_weak); free(rel);
        free(mod); free(syms); free(names); free(weak);
        snprintf(why, n, "out of memory");
        return NULL;
    }
    for (u32 i = 0; i < exp_count; i++) syms[i] = (RtSym){pool.data + exp_tmp[i].name, exp_tmp[i].addr};
    for (u32 i = 0; i < imp_count; i++) { names[i] = pool.data + imp_offs[i]; weak[i] = imp_weak[i]; }
    free(exp_tmp); free(imp_offs); free(imp_weak);

    *mod = (RtModule){pool.data + name_off, base, image_size, text_end, has_init ? base + init_off : base,
                      funcs, func_count, syms, exp_count, names, weak, imp_count, rel, rel_count,
                      pool.data + build_id_off, entries, entry_count, NULL, 0};
    return mod;
}
