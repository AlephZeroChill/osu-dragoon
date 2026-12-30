"""The command lists' short way (runtime/gpu.c): registers that only hold a value are written without asking which method it is,
and the macro unit runs most instructions without a call each. Random command lists have to leave the same registers, memory,
draws and counts as the long way, which is the same code with every method said to do more than hold a value; and random macros
the same as one instruction after the other. Made-up command lists: no game files."""
from pathlib import Path
import os
import platform
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parent.parent
HAVE_CLANG = os.name != 'nt' and shutil.which('clang') is not None and \
    platform.machine() in (('arm64',) if sys.platform == 'darwin' else ('x86_64', 'AMD64'))

SOURCE = r"""
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "gpu_backend.h"

#define VA_DATA 0x10000000ull
#define VA_LIST 0x30000000ull
#define DATA 0x8000
#define LIST 0x4000
static u8 data[DATA];
static u32 list[LIST];

/* Everything that anybody outside is told, in order. */
static u64 told;
static void tell(u64 x) { told = (told ^ x) * 0x9E3779B97F4A7C15ull; told ^= told >> 29; }

u64 gpu_va_to_guest(u64 va) {
    if (va >= VA_DATA && va < VA_DATA + DATA) return (u64)(uintptr_t)(data + (va - VA_DATA));
    if (va >= VA_LIST && va < VA_LIST + sizeof list) return (u64)(uintptr_t)list + (va - VA_LIST);
    return 0;
}
void gpu_rb_wrote(u64 guest, u64 bytes) { (void)guest; (void)bytes; }
void gpu_rb_semaphore(u64 guest) { (void)guest; }
int kernel_rb_gpu_clock(u64 *fixed_ns, i64 *off) { *fixed_ns = 0; *off = 0; return 1; }
u64 rt_now_ns(void) { return 0; }
_Noreturn void rt_fatal(const char *fmt, ...) { puts(fmt); exit(1); }
u64 rt_clock_ns(void) { return 0; }
u32 gpu_syncpt_min[SYNCPT_MAX], gpu_syncpt_max[SYNCPT_MAX];
#ifdef __linux__   /* (no rollback here: nothing runs apart from the game's memory) */
#include "gpu_apart.h"
volatile int gpu_apart_ask;
int gpu_apart_on;
const u32 *gpu_apart_stop(const u32 *w, u64 at, u64 n) { (void)at; (void)n; return w; }
const u32 *gpu_apart_list(u32 entry) { (void)entry; return NULL; }
void gpu_apart_entries(const u64 *entries, u32 count, u32 at) { (void)entries; (void)count; (void)at; }
const void *gpu_apart_read(const void *host, u64 n) { (void)n; return host; }
int gpu_apart_write(u64 guest, const void *src, u64 n) { (void)guest; (void)src; (void)n; return 0; }
void gpu_apart_missed(u64 guest, u64 n) { (void)guest; (void)n; }
#endif

static void registers(const u32 *r) { for (u32 i = 0; i < 0x1000; i += 2) tell(*(const u64 *)(r + i)); }
static void clear(const u32 *r, u32 a) { registers(r); tell(a); }
static void draw(const u32 *r, const CbBinding cb[STAGES][18], int indexed) {
    registers(r);
    for (u32 s = 0; s < STAGES; s++) for (u32 i = 0; i < 18; i++) { tell(cb[s][i].address); tell(cb[s][i].size); }
    tell((u64)indexed);
}
static void present(u64 g, u32 w, u32 h) { (void)g; (void)w; (void)h; }
static void blit2d(const u32 *r) { registers(r); }
static void dispatch(const u32 *r, const u32 *q) { registers(r); (void)q; }
static int copy(u64 d, u64 s, u64 b) { (void)d; (void)s; (void)b; return 0; }
static void range(u64 v, u64 b) { (void)v; (void)b; }
static u64 streamed;
static void stream_wrote(u64 va, u64 bytes) { (void)va; streamed += bytes; }
static void nothing(void) {}
static int none(void) { return 0; }
static DWORD thread(void) { return 0; }
static void report(void (*f)(const char *)) { (void)f; }
static void *output(void) { return NULL; }
GfxBackend gfx_backend = {
    .clear = clear, .draw = draw, .present = present, .blit2d = blit2d, .dispatch = dispatch, .copy_resident = copy,
    .resident_flush = range, .resident_written = range, .stream_wrote = stream_wrote, .guest_wrote = range,
    .stream_end = nothing, .gpu_unmapped = range, .guest_unmapped = range, .draw_logging = none, .status_lines = nothing,
    .closing = nothing, .lock_owner = thread, .last_enter_thread = thread, .report_compiles = report, .display_output = output,
};

#include "gpu.c"

static u64 state;
static u32 rnd(u32 n) {
    state = state * 6364136223846793005ull + 1442695040888963407ull;
    return (u32)((state >> 33) % n);
}
static u32 any(void) { return rnd(1u << 31) << 1 ^ rnd(1u << 31); }

/* Methods that do more than hold a value, or are beside one. */
static const u32 near[] = {0x046, 0x048, 0x06C, 0x06D, 0x0B2, 0x585, 0x674, 0x6C3, 0x8E0, 0x8E4, 0x8F3, 0x904, 0x90C, 0x914, 0x91C, 0x924, 0x35D, 0x5F8, 0xDF0};
#define NEAR (near[rnd(sizeof near / sizeof *near)] - rnd(6))

/* A macro that ends: branches only go on, and it leaves the methods that write to memory alone. */
static u32 instruction(u32 left) {
    u32 op = any() & ~7u, kinds[] = {0, 1, 1, 1, 2, 3, 4, 5, 7};
    u32 kind = kinds[rnd(9)];
    if (kind == 7) return (op & 0x3FF8u & ~0x80u) | (1 + rnd(left < 6 ? left : 6)) << 14 | 7;
    if (rnd(12)) op &= ~0x80u;   /* (else it is the last but one) */
    return op | kind;
}

/* Each begins with the method that it sends to first, one after the other or always the same. */
static void upload(Engine *e) {
    for (u32 at = 0; at < 0x40; at++) {
        u32 *code = e->mme->code + at * 32;
        e->mme->start[at] = at * 32;
        code[0] = 0x21 | (NEAR | rnd(2) << 12) << 14;
        code[1] = 0x41 | 1 << 11 | rnd(0x20000) << 14;   /* (sends the first argument and a number) */
        for (u32 i = 2; i < 30; i++) code[i] = instruction(30 - i);
        code[30] = 0x81;
        code[31] = 1;
    }
}

static u32 make_list(int first) {
    u32 n = 0;
#define HEAD(mode, sub, m, count) (list[n++] = (u32)(mode) << 29 | (u32)(count) << 16 | (u32)(sub) << 13 | (u32)(m))
    if (first) { HEAD(0, 0, 0, 1); list[n++] = CLASS_3D; HEAD(0, 1, 0, 1); list[n++] = CLASS_COMPUTE; HEAD(0, 3, 0, 1); list[n++] = CLASS_2D; }
    while (n < LIST - 600) {
        u32 mode = (u32[]){0, 0, 0, 1, 1, 2, 3, 4, 4, 4, 5}[rnd(11)], sub = rnd(12) ? 0 : (u32[]){1, 2, 3, 5}[rnd(4)];
        u32 m = rnd(3) ? 0x40 + rnd(0xDC0) : NEAR, count = rnd(6) ? 1 + rnd(9) : rnd(60);
        switch (rnd(20)) {
        case 0:   /* constant buffer data, to real memory */
            HEAD(1, 0, 0x8E1, 3); list[n++] = 0; list[n++] = (u32)VA_DATA; list[n++] = rnd(DATA / 4 - 64) * 4;
            HEAD(rnd(2) ? 0 : 2, 0, 0x8E4, count = 1 + rnd(16));
            while (count--) list[n++] = any();
            continue;
        case 1:   /* a macro */
            HEAD(((u32[]){0, 1, 2, 5}[rnd(4)]), 0, 0xE00 + rnd(0x40) * 2, count = 1 + rnd(2));
            while (count--) list[n++] = any();
            continue;
        case 2: HEAD(4, 0, 0xE00 + rnd(0x40) * 2, rnd(0x2000)); continue;
        case 3: HEAD(4, 0, rnd(2) ? 0x585 : 0x674, rnd(0x2000)); continue;
        }
        if (mode <= 1 && m + count > 0xE00) continue;   /* (macros are above) */
        HEAD(mode, sub, m, mode == 4 ? rnd(0x2000) : count);
        if (mode != 4) while (count--) list[n++] = any();
    }
    /* The last command may say that more follows than there is. */
    if (rnd(2)) { HEAD(0, 0, 0x200 + rnd(0x100), 40); for (u32 k = rnd(39); k; k--) list[n++] = any(); }
    return n;
}

typedef struct Result { u64 told, streamed, methods, draws; Engine e[3]; Mme mme; u8 data[DATA]; } Result;

static void take(Result *r, u32 channel) {
    r->told = told; r->streamed = streamed; r->methods = gpu_stat_methods; r->draws = gpu_stat_draws;
    u32 subs[] = {0, 1, 3};
    for (u32 i = 0; i < 3; i++) {
        Engine *e = channels[channel].sub[subs[i]];
        r->e[i] = *e;
        if (e->mme) { r->mme = *e->mme; r->mme.params = NULL; r->mme.cap = 0; }
        r->e[i].mme = NULL;
    }
    memcpy(r->data, data, DATA);
}

int main(int argc, char **argv) {
    static Result a, b;
    u64 total = 0;
    acts_init();
    static u8 usual[sizeof acts];
    static u16 usual_below[sizeof acts_below / 2];
    memcpy(usual, acts, sizeof acts);
    memcpy(usual_below, acts_below, sizeof acts_below);
    for (u32 seed = 1; seed <= (argc > 1 ? (u32)atoi(argv[1]) : 12); seed++) {
        /* 0: the short way. 1: every method "acts", so that each goes through engine_method. */
        for (u32 way = 0; way < 2; way++) {
            u32 channel = seed * 2 + way;
            told = streamed = gpu_stat_methods = gpu_stat_draws = 0;
            memset(data, 0, DATA);
            state = seed;
            for (u32 k = 0; k < 8; k++) {
                if (way) for (u32 m = 0; m < 0x2000; m++) { acts[m] = 1; acts_below[m + 1] = (u16)(m + 1); }
                else { memcpy(acts, usual, sizeof acts); memcpy(acts_below, usual_below, sizeof acts_below); }
                u32 n = make_list(!k);
                if (k == 1) {
                    Engine *e = channels[channel & 0xFF].sub[0];
                    u64 now = state;
                    state = seed + 1000;
                    upload(e);
                    state = now;
                }
                u64 entry = VA_LIST | (u64)n << 42;
                gpu_submit(channel, &entry, 1);
            }
            take(way ? &b : &a, channel & 0xFF);
        }
        total += a.methods;
        if (memcmp(&a, &b, sizeof a)) {
            printf("seed %u: told %d, streamed %d, %llu and %llu methods, %llu and %llu draws, memory %d\n", seed, a.told == b.told, a.streamed == b.streamed,
                   (unsigned long long)a.methods, (unsigned long long)b.methods, (unsigned long long)a.draws, (unsigned long long)b.draws, !memcmp(a.data, b.data, DATA));
            for (u32 i = 0; i < 0x1000; i++) if (a.e[0].regs[i] != b.e[0].regs[i]) printf("  register %#x: %#x and %#x\n", i, a.e[0].regs[i], b.e[0].regs[i]);
            return 1;
        }
    }
    /* Macros: the loop in mme_call against one step after the other. */
    memcpy(acts, usual, sizeof acts);
    static Engine e[2];
    static Mme mme[2];
    u64 steps = 0, first = 0;
    for (u32 seed = 1; seed <= 1000; seed++) {
        u32 params[4];
        for (u32 way = 0; way < 2; way++) {
            state = seed;
            memset(&e[way], 0, sizeof e[way]);
            e[way].cls = CLASS_3D;
            e[way].mme = &mme[way];
            upload(&e[way]);
            for (u32 i = 0; i < 4; i++) params[i] = any();
            for (u32 i = 0x40; i < 0xE00; i++) e[way].regs[i] = any();
            e[way].regs[0x8E1] = 0; e[way].regs[0x8E2] = (u32)VA_DATA; e[way].regs[0x8E3] = 0;
            memset(data, 0, DATA);
            told = 0;
            if (way) {
                MmeRun m = {&channels[0], &e[way], {0}, 0, 1, 0, params, 4};
                m.r[1] = params[0];
                u32 pc = mme[way].start[seed & 0x3F];
                for (u32 k = 0; pc != ~0u && k < 1000000; k++, steps++) pc = mme_step(&m, mme[way].code, pc, 0);
            } else mme_call(&channels[0], &e[way], seed & 0x3F, params, 4);
            for (u32 i = 0; i < DATA; i += 8) tell(*(u64 *)(data + i));
            e[way].mme = NULL;
            if (!way) first = told;
        }
        if (first != told || memcmp(&e[0], &e[1], sizeof e[0]) || memcmp(&mme[0], &mme[1], sizeof mme[0])) { printf("macro %u\n", seed); return 1; }
    }
    /* A method that a macro sends to does what it does by itself. */
    for (u32 m = 0x40; m < 0xE00; m++) {
        u64 said = 0;
        for (u32 way = 0; way < 2; way++) {
            state = m;
            memset(&e[way], 0, sizeof e[way]);
            memset(&mme[way], 0, sizeof mme[way]);
            e[way].cls = CLASS_3D;
            e[way].mme = &mme[way];
            for (u32 i = 0x40; i < 0xE00; i++) e[way].regs[i] = any();
            e[way].regs[0x8E1] = 0; e[way].regs[0x8E2] = (u32)VA_DATA; e[way].regs[0x8E3] = 0;
            e[way].regs[0x45] = 100;   /* (not where this macro is) */
            u32 value = any(), code[] = {0x21 | m << 14, 0x41 | 1 << 11 | 0x80, 1};
            memcpy(mme[way].code, code, sizeof code);
            memset(data, 0, DATA);
            told = 0;
            if (way) engine_method(&channels[0], &e[way], m, value);
            else mme_call(&channels[0], &e[way], 0, &value, 1);
            for (u32 i = 0; i < DATA; i += 8) tell(*(u64 *)(data + i));
            e[way].mme = NULL;
            if (!way) said = told;
        }
        if (said != told || memcmp(&e[0], &e[1], sizeof e[0]) || memcmp(&mme[0], &mme[1], sizeof mme[0])) { printf("method %#x from a macro\n", m); return 1; }
    }
    printf("%llu methods, %llu macro steps\n", (unsigned long long)total, (unsigned long long)steps);
    return 0;
}
"""


@unittest.skipUnless(HAVE_CLANG, 'needs clang on x86-64 Linux or an Apple silicon Mac')
class GpuRegisterTests(unittest.TestCase):
    def test_the_short_way(self):
        with tempfile.TemporaryDirectory(prefix='registers ') as folder:
            source, program = os.path.join(folder, 'registers.c'), os.path.join(folder, 'registers')
            Path(source).write_text(SOURCE, encoding='utf-8')
            layer = ['runtime/linux/win32.c'] + (['runtime/macos/memory.c', 'runtime/macos/platform.c'] if sys.platform == 'darwin' else ['-lpthread'])
            built = subprocess.run(['clang', '-O1', '-w', '-I', 'runtime/macos/include', '-I', 'runtime/linux/include', '-I', 'runtime', source,
                                    *layer, '-o', program], cwd=ROOT, capture_output=True, text=True)
            self.assertEqual(built.returncode, 0, built.stdout + built.stderr)
            env = {k: v for k, v in os.environ.items() if not k.startswith('SSBU_')}
            r = subprocess.run([program], capture_output=True, text=True, env=env, timeout=120)
            self.assertEqual(r.returncode, 0, r.stdout[-3000:] + r.stderr[-1000:])
            self.assertRegex(r.stdout, r'\d{6,} methods, \d{4,} macro steps')


if __name__ == '__main__':
    unittest.main()
