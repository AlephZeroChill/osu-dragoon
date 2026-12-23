#define _CRT_SECURE_NO_WARNINGS
/* The tables of a module from its file (tools/dragoon.py writes it), in place of the g_module.c of a recompiled game. */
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
        0x71016d5e50, 0x71017547f0, 0x7101755160, 0x710015e200};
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
