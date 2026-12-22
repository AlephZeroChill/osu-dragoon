#include "game.h"
extern "C" {
extern void (*const init_start[])(void) __attribute__((visibility("hidden")));
extern void (*const init_end[])(void) __attribute__((visibility("hidden")));
__attribute__((visibility("hidden"))) void module_init(void) { for (auto *f = init_start; f < init_end; f++) (*f)(); }
int subsdk_calls;
static struct Count { Count() { subsdk_calls = 40; } } count;
int subsdk_sum(int a, int b) { return subsdk_calls++, a + b; }
void subsdk_throw(int x) { if (x) throw x; }
}
