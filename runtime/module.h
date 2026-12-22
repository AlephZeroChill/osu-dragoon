/* What the recompiler emits for each module, for the host loader. */
#pragma once
#include "recomp.h"

typedef struct RtFunc { u64 addr; GuestFn *fn; } RtFunc;          /* guest entry -> native code */
typedef struct RtSym { const char *name; u64 addr; } RtSym;       /* exported symbol */
typedef struct RtReloc { u64 offset; i64 addend; u32 import; } RtReloc;   /* *(base + offset) = symbol + addend */

#ifdef SSBU_DRAGOON
/* These instructions take the place of the one at `offset`. */
typedef struct RtPatch { u32 offset, switched /* only with rt_code_patches_on() */, count, words[3]; } RtPatch;
#endif

typedef struct RtModule {
    const char *name;
    u64 base, image_size, text_size, init;
    const RtFunc *funcs;
    u32 func_count;
    const RtSym *exports;
    u32 export_count;
    const char *const *imports;      /* every symbol a relocation refers to, own exports included */
    const u8 *import_weak;           /* weak references resolve to 0 when nothing defines them */
    u32 import_count;
    const RtReloc *relocs;
    u32 reloc_count;
    const char *build_id;            /* hex, trailing zeros dropped: identifies an NRO the game loads */
#ifdef SSBU_DRAGOON
    const u32 *entries;              /* where functions start, as offsets in order (funcs has only the replaced ones) */
    u32 entry_count;
    const struct RtPatch *patches;   /* code patches (tools/recomp.py CODE_PATCHES, and this PC's own) */
    u32 patch_count;
#endif
} RtModule;

/* Modules the game loads at run time (NROs), recompiled ahead of time at fixed addresses. */
extern const RtModule *const rt_nro_modules[];
extern const u32 rt_nro_count;
