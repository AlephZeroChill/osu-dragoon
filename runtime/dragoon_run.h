/* The game's own code without a recompiled game: Dragoon compiles it while it runs (docs/DRAGOON.md).
 *
 * A build with SSBU_DRAGOON has no lifted C. The modules' images and tables are data (dragoon_modules.c
 * reads them from the game's own files), and every guest function is reached through a small stub that dragoon_enter makes, so
 * the rest of the runtime still calls guest code as `rt_lookup(address)(cpu)`. */
#pragma once
#include "module.h"

#ifdef __cplusplus
extern "C" {
#endif

/* All code lies in these 4 GiB: the modules, and the addresses standing for native functions. */
#define DRAGOON_CODE 0x7100000000ull
#define DRAGOON_CODE_SIZE 0x100000000ull

/* dir: the modules' folder, which keeps a list of what the game's code ran (ran.bin). */
void dragoon_start(const char *dir);
/* A module's code is in place and may be run. */
void dragoon_code(u64 start, u64 size, int of_plugin);
/* Compiles the module's functions on other threads, those first that the game needed the last time. Call it when the
 * module's code is in place and what replaces it natively is known. */
void dragoon_ahead(const RtModule *mod);
/* The module's code patches, before anything of it runs. */
void dragoon_patches(const RtModule *mod);
/* From now on rt_inline_hook is called each time before the instruction there runs. */
void dragoon_inline(u64 addr);
/* hle_skyline.c: fn(c, arg) there, which runs no guest code. If it changes c->pc, the guest goes on there instead. */
void rt_inline_native(u64 at, void (*fn)(Cpu *c, u64 arg), u64 arg);
/* Code there was written over. */
void dragoon_changed(u64 start, u64 size);
/* From now on the dispatch table has a native function for this guest address. */
void dragoon_watch(u64 addr, GuestFn *fn);

/* Runs guest code from there until it returns to where x30 says. The first one always is the same for an address. */
GuestFn *dragoon_enter(u64 addr);
/* The same, but the guest's own code runs there even if the dispatch table has something else. */
GuestFn *dragoon_original(u64 addr);
/* orig(c) as the last thing that a native function does: the run that called it goes on with the game's own code. */
void dragoon_last(Cpu *c, GuestFn *orig);
/* Tail-jump to guest address `target` at host stack depth 0 (for rt_wrap_symbol / rt_hook_function wrappers). */
void dragoon_tail_call(Cpu *c, u64 target);
/* Retry the current HLE/wrap call on the next scheduling slice (yielded at host stack depth 0). */
void dragoon_retry_call(Cpu *c);
/* Return-trampoline post-hook: run `post(c, user)` when the wrapped guest function returns, keeping host stack depth 0. */
void dragoon_hook_after(Cpu *c, void (*post)(Cpu *c, u64 user), u64 user);
/* Run one scheduling slice for `c` at host depth 1 until `c->stop` is set, RETRY_CALL yields, or
 * `c->pc == back && c->sp == bottom`. Returns 1 if the thread returned to `(back, bottom)`, 0 otherwise. */
int dragoon_run_slice(Cpu *c, u64 back, u64 bottom);
/* Before dragoon_watch: this native function runs no guest code but with dragoon_last, does not wait and always comes back.
 * Compiled code then calls it directly. */
void dragoon_leaf(GuestFn *fn);
/* nn::os::GetSystemTick, as its wrapper in hle_fight_test.c has it. */
void dragoon_tick(Cpu *c);
/* A function that calls wrap(c, orig). */
GuestFn *dragoon_wrapper(void (*wrap)(Cpu *c, GuestFn *orig), GuestFn *orig);

/* Where a thread's guest code is: the innermost pc (exact unless compiled code is running), then return addresses.
 * thread: 0 for this one, or on Windows another one's id. */
int dragoon_frames(u32 thread, u64 *pcs, int max);
/* The guest code that this host address was compiled from, or 0. */
u64 dragoon_guest_of(u64 host);
void dragoon_status(void);
/* Return freed precompile heap memory to the OS once the background queue drains (Linux). */
void dragoon_trim_if_idle(void);
/* The program ends well: notes what was compiled for the next start. Only the first call does anything. */
void dragoon_end(void);
/* With SSBU_DRAGOON_PROFILE: counting how often code runs begins anew. */
void dragoon_profile_clear(void);

/* Module 0 to 2 of the game's program (main, subsdk0, sdk) from its folder: its tables, and its image without relocations,
 * to be freed. NULL and why if it cannot be used. */
const RtModule *dragoon_boot_module(const char *exefs, u32 index, u8 **image, u64 *image_size, char *why, size_t n);
/* A modding plugin's tables from the file tools/dragoon.py wrote, or NULL and why. */
const RtModule *dragoon_module(const char *path, char *why, size_t n);
/* A module's tables parsed directly from an NRO image in memory (nn::ro::LoadModule without pre-extracting NROs). */
const RtModule *dragoon_nro_from_memory(const u8 *raw, u64 raw_size, u64 base, char *why, size_t n);
/* Parse an NRO image (from memory or a file), synthesizing DWARF unwind tables when absent (Skyline plugins).
 * image_out receives a malloc'd buffer ready for map_module() (caller frees after mapping). */
const RtModule *dragoon_nro_load(const u8 *raw, u64 raw_size, u64 base, const char *name_override, int own_exports,
                                 u8 **image_out, u64 *image_size_out, char *why, size_t n);
const RtModule *dragoon_nro_from_file(const char *path, u64 base, const char *name_override, int own_exports,
                                      u8 **image_out, u64 *image_size_out, char *why, size_t n);

/* What tools/dragoon.py compiles in: the runtime's wrapped/exported functions table, a number for the set of native
 * functions that there are, and the code patches of the game's program by build id. */
typedef void RtGameFn(void);
typedef struct RtGameFunc { const char *name; RtGameFn *fn; u64 addr; GuestFn **orig; } RtGameFunc;
extern const RtGameFunc rt_game_funcs[];
extern const u32 rt_game_func_count;

typedef struct RtBuiltPatch { const char *build_id; u32 was; RtPatch patch; } RtBuiltPatch;
extern const u64 rt_dragoon_runtime;
extern const RtBuiltPatch rt_dragoon_patches[];
extern const u32 rt_dragoon_patch_count;

/* host.c: the dispatch table's function for this address, or NULL where the guest's own code runs. */
GuestFn *rt_native_at(u64 addr);

#ifdef __cplusplus
}
#endif
