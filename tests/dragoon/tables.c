/* The tables that runtime/dragoon_modules.c makes of a game's program, as text: tests/test_dragoon.py compares them with what
 * tools/recomp.py finds. tables <exefs> <where the images go>. The test adds natives.c: every native function's name. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "dragoon_run.h"
#include "game_dll.h"
#include "host.h"

int rb_on = 1;   /* (with the wrappers that only rollback needs) */
static struct { RtGameFn *wrap; GuestFn *orig; } wrapper[4096];
static u32 wrappers;
static char marks[2][4096];   /* (an address in the first stands for the guest's own code, one in the second for a wrapper) */

GuestFn *dragoon_original(u64 addr) { (void)addr; return (GuestFn *)&marks[0][0]; }
GuestFn *dragoon_wrapper(void (*wrap)(Cpu *, GuestFn *), GuestFn *orig) {
    wrapper[wrappers].wrap = (RtGameFn *)wrap;
    wrapper[wrappers].orig = orig;
    return (GuestFn *)&marks[1][wrappers++];
}
void dragoon_leaf(GuestFn *fn) { (void)fn; }
void dragoon_tick(Cpu *c) { (void)c; }
void rt_guest_setjmp(Cpu *c) { (void)c; }

static void say(GuestFn *fn) {
    char *at = (char *)fn;
    if (at == marks[0]) return;
    if (at >= marks[1] && at < marks[1] + sizeof marks[1]) {
        say(wrapper[at - marks[1]].orig);
        fn = (GuestFn *)wrapper[at - marks[1]].wrap;
    }
    if (fn == dragoon_tick) { printf(" tick"); return; }
    if (fn == rt_guest_setjmp) { printf(" rt_guest_setjmp"); return; }
    for (u32 k = 0; k < hle_count; k++) if (hle_table[k].fn == fn) { printf(" hle_%s", hle_table[k].name); return; }
    for (u32 k = 0; k < rt_game_func_count; k++) if (rt_game_funcs[k].fn == (RtGameFn *)fn) { printf(" %s", rt_game_funcs[k].name); return; }
    printf(" ?");
}

int main(int argc, char **argv) {
    static const char *const NAMES[] = {"main", "subsdk0", "sdk"};
    for (u32 m = 0; argc > 2 && m < 3; m++) {
        char why[256], path[1200];
        u8 *image;
        u64 size;
        const RtModule *mod = dragoon_boot_module(argv[1], m, &image, &size, why, sizeof why);
        if (!mod) { printf("%s: %s\n", NAMES[m], why); return 1; }
        printf("module %s %llx %llx %llx %llx %s\n", mod->name, mod->base, mod->image_size, mod->text_size, mod->init, mod->build_id);
        for (u32 i = 0; i < mod->entry_count; i++) printf("entry %x\n", mod->entries[i]);
        for (u32 i = 0; i < mod->export_count; i++) printf("export %llx %s\n", mod->exports[i].addr, mod->exports[i].name);
        for (u32 i = 0; i < mod->import_count; i++) printf("import %u %s\n", mod->import_weak[i], mod->imports[i]);
        for (u32 i = 0; i < mod->reloc_count; i++) printf("reloc %llx %lld %u\n", mod->relocs[i].offset, mod->relocs[i].addend, mod->relocs[i].import);
        for (u32 i = 0; i < mod->func_count; i++) { printf("native %llx", mod->funcs[i].addr); say(mod->funcs[i].fn); printf("\n"); }
        for (u32 i = 0; i < mod->patch_count; i++) {
            const RtPatch *p = &mod->patches[i];
            printf("patch %x %u", p->offset, p->switched);
            for (u32 k = 0; k < p->count; k++) printf(" %x", p->words[k]);
            printf("\n");
        }
        snprintf(path, sizeof path, "%s/%s.image", argv[2], mod->name);
        FILE *f = fopen(path, "wb");
        if (!f || fwrite(image, 1, size, f) != size || fclose(f)) return 1;
        free(image);
    }
    return 0;
}
