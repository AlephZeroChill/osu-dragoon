// A module the made-up game loads while it runs.
#include "game.h"
extern "C" {
extern void (*const init_start[])(void) __attribute__((visibility("hidden")));
extern void (*const init_end[])(void) __attribute__((visibility("hidden")));
__attribute__((visibility("hidden"))) void module_init(void) { for (auto *f = init_start; f < init_end; f++) (*f)(); }
static int calls;
static struct Start { Start() { calls = 100; } } start;
struct Count { ~Count() { calls++; } };
// Addresses in its data, which are only right where the module was meant to be.
static int twice(int x) { return x * 2; }
static int flipped(int x) { return x ^ 0x55; }
static int (*const volatile table[])(int) = {twice, flipped};
int nro_run(int (*call)(int), int x) {
    Count c;
    switch (x % 7) {
    case 0: return call(x) + calls;
    case 1: return table[0](call(x + 1));
    case 2: return table[1](call(x));
    case 3: return call(x * x) - calls;
    case 4: return call(-x);
    case 5: return call(x) + 7;
    default: return calls;
    }
}
}
