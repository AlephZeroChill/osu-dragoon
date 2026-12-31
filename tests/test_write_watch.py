"""The write watch of the Linux build (GetWriteWatch and ResetWriteWatch in runtime/linux/win32.c) against a list of what was
really written, with random writes, questions, resets and pages given back. The game's memory is only watched where somebody
has asked, in blocks of 2 MB: a block's first answer may name pages that nobody wrote, but none may ever be missing, and after
that the answers are exact. With SSBU_LARGE_PAGES=0, for rollback, and with page protection instead of the kernel's watch
(SSBU_WRITE_WATCH=protect) they are exact from the start."""
from pathlib import Path
import os
import platform
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parent.parent

SOURCE = r"""
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <windows.h>

const char *rt_ww_mode(void);
int rt_ww_fault(void *address);
void rt_ww_prepare_write(void *p, size_t n);
#ifdef ROLLBACK
int rb_on = 1;
#endif
#ifdef MARKS
int rt_marks_wanted(void) { return 1; }
#endif

#define AREA ((unsigned char *)0x4400000000ull)
#define PAGES 12000   /* (23 blocks of 512 and a part of one) */
#define BLOCK 512
static unsigned char wrote[PAGES], may[PAGES], asked[PAGES / BLOCK + 1];
static int exact;

static void fault(int s, siginfo_t *i, void *c) { (void)s; (void)c; if (!rt_ww_fault(i->si_addr)) _exit(9); }

static unsigned long long state;
static unsigned rnd(unsigned n) {
    state = state * 6364136223846793005ull + 1442695040888963407ull;
    return (unsigned)((state >> 33) % n);
}

/* The whole of a block is watched from the first question on. Until then nobody noted what was written. */
static void question(int lo, int hi) {
    for (int b = lo / BLOCK; b <= (hi - 1) / BLOCK; b++) {
        if (!asked[b] && !exact) for (int p = b * BLOCK; p < (b + 1) * BLOCK && p < PAGES; p++) may[p] = 1;
        asked[b] = 1;
    }
}

/* How much of the area is in large pages, in KB. */
static long large(void) {
    FILE *f = fopen("/proc/self/smaps", "r");
    char line[512];
    unsigned long long lo = 0, hi;
    long kb = 0, n;
    while (f && fgets(line, sizeof line, f)) {
        unsigned long long a, b;
        if (sscanf(line, "%llx-%llx ", &a, &b) == 2) { lo = a; hi = b; }
        else if (lo >= (unsigned long long)AREA && lo < (unsigned long long)AREA + PAGES * 4096ull && sscanf(line, "AnonHugePages: %ld", &n) == 1) kb += n;
    }
    (void)hi;
    if (f) fclose(f);
    return kb;
}

int main(int argc, char **argv) {
    exact = argc > 1 && !strcmp(argv[1], "exact");
    state = argc > 2 ? strtoull(argv[2], NULL, 0) : 1;
    struct sigaction sa = {0};
    sa.sa_sigaction = fault;
    sa.sa_flags = SA_SIGINFO;
    sigaction(SIGSEGV, &sa, NULL);
    if (VirtualAlloc(AREA, PAGES * 4096ull, MEM_RESERVE | MEM_WRITE_WATCH, PAGE_READWRITE) != AREA) return 2;
    if (!VirtualAlloc(AREA, PAGES * 4096ull, MEM_COMMIT, PAGE_READWRITE)) return 3;
    AREA[4096 * 5] = 1;
    AREA[2 * BLOCK * 4096] = 1;
    wrote[5] = wrote[2 * BLOCK] = 1;
    printf("%s; %ld KB in large pages\n", rt_ww_mode(), large());
    int pipes[2];
    if (pipe(pipes)) return 4;
    static void *list[PAGES];
    static unsigned char told[PAGES];
    unsigned long questions = 0, more = 0;
    for (int step = 0; step < 6000; step++) {
        int lo = (int)rnd(PAGES), n = 1 + (int)rnd(rnd(4) ? 40 : 2500), hi = lo + n < PAGES ? lo + n : PAGES;
        unsigned what = rnd(100);
        if (what < 50) {
            for (int k = 0; k < 8; k++) { int p = lo + (int)rnd((unsigned)(hi - lo)); AREA[p * 4096ull + rnd(4096)]++; wrote[p] = 1; }
        } else if (what < 60) {   /* (the system writes it, as when a file is read) */
            if (write(pipes[1], "watch", 5) != 5) return 5;
            rt_ww_prepare_write(AREA + lo * 4096ull + 100, 5);
            if (read(pipes[0], AREA + lo * 4096ull + 100, 5) != 5) return 6;
            wrote[lo] = 1;
        } else if (what < 63) {
            if (!VirtualFree(AREA + lo * 4096ull, (hi - lo) * 4096ull, MEM_DECOMMIT)) return 7;
            if (!VirtualAlloc(AREA + lo * 4096ull, (hi - lo) * 4096ull, MEM_COMMIT, PAGE_READWRITE)) return 8;
            memset(wrote + lo, 0, (size_t)(hi - lo));
            for (int p = lo; p < hi; p++) if (asked[p / BLOCK]) may[p] = 0;
        } else if (what < 75) {
            question(lo, hi);
            if (ResetWriteWatch(AREA + lo * 4096ull, (hi - lo) * 4096ull)) return 9;
            memset(wrote + lo, 0, (size_t)(hi - lo));
            memset(may + lo, 0, (size_t)(hi - lo));
        } else {
            int reset = what < 90;
            ULONG_PTR count = PAGES;
            question(lo, hi);
            if (GetWriteWatch(reset ? WRITE_WATCH_FLAG_RESET : 0, AREA + lo * 4096ull, (hi - lo) * 4096ull, list, &count, NULL)) return 10;
            memset(told, 0, sizeof told);
            for (ULONG_PTR i = 0; i < count; i++) {
                size_t p = ((unsigned char *)list[i] - AREA) / 4096;
                if (p < (size_t)lo || p >= (size_t)hi) { printf("step %d: page %zu is not in %d..%d\n", step, p, lo, hi); return 1; }
                told[p] = 1;
            }
            for (int p = lo; p < hi; p++) {
                if (wrote[p] && !told[p]) { printf("step %d: a write to page %d is missing\n", step, p); return 1; }
                if (told[p] && !wrote[p] && !may[p]) { printf("step %d: nobody wrote page %d\n", step, p); return 1; }
                more += told[p] && !wrote[p];
            }
            if (reset) { memset(wrote + lo, 0, (size_t)(hi - lo)); memset(may + lo, 0, (size_t)(hi - lo)); }
            questions++;
        }
    }
    printf("%lu questions, %lu pages more than were written\n", questions, more);
    return 0;
}
"""


@unittest.skipUnless(sys.platform.startswith('linux') and platform.machine() == 'x86_64' and shutil.which('clang'), 'needs clang on x86-64 Linux')
class WriteWatchTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.dir = tempfile.mkdtemp(prefix='watchtest ')
        cls.addClassCleanup(shutil.rmtree, cls.dir, True)
        source = os.path.join(cls.dir, 'watch.c')
        Path(source).write_text(SOURCE, encoding='utf-8')
        cls.programs = {}
        for name, flags in ('plain', []), ('rollback', ['-DROLLBACK']), ('rollback_marks', ['-DROLLBACK', '-DMARKS']):
            cls.programs[name] = os.path.join(cls.dir, name)
            r = subprocess.run(['clang', '-O1', '-w', *flags, '-I', 'runtime/macos/include', '-I', 'runtime/linux/include', '-I', 'runtime', source,
                                'runtime/linux/win32.c', '-lpthread', '-o', cls.programs[name]], cwd=ROOT, capture_output=True, text=True)
            if r.returncode:
                raise AssertionError('the test program did not build:\n' + r.stderr)

    def watch(self, *arguments, program='plain', **settings):
        env = {k: v for k, v in os.environ.items() if not k.startswith('SSBU_')}
        said = ''
        for seed in range(1, 9):
            r = subprocess.run([self.programs[program], *(arguments or ['']), str(seed)], capture_output=True, text=True, env={**env, **settings}, timeout=120)
            self.assertEqual(r.returncode, 0, f'seed {seed}: ' + r.stdout + r.stderr)
            self.assertRegex(r.stdout, r'\d{3,} questions')
            said = r.stdout
        return said

    def test_only_where_somebody_asked(self):
        said = self.watch()
        enabled = Path('/sys/kernel/mm/transparent_hugepage/enabled')
        if said.startswith('kernel') and enabled.exists() and '[never]' not in enabled.read_text():
            self.assertNotIn('; 0 KB in large pages', said)

    def test_all_of_it(self):
        said = self.watch('exact', SSBU_LARGE_PAGES='0')
        self.assertIn('; 0 KB in large pages', said)
        self.assertIn(' 0 pages more', said)

    def test_rollback(self):
        self.assertIn('; 0 KB in large pages', self.watch('exact', program='rollback'))

    def test_rollback_with_marks(self):
        said = self.watch(program='rollback_marks')
        enabled = Path('/sys/kernel/mm/transparent_hugepage/enabled')
        if said.startswith('kernel') and enabled.exists() and '[never]' not in enabled.read_text():
            self.assertNotIn('; 0 KB in large pages', said)

    def test_page_protection(self):
        said = self.watch('exact', SSBU_WRITE_WATCH='protect')
        self.assertIn('page protection', said)


if __name__ == '__main__':
    unittest.main()
