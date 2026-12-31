/* The game's threads apart from the others, on a processor with several L3 caches (Ryzen with 12 cores or more).
 *
 * The renderer and the graphics driver push the game's data out of the cache that they share with it. With the game's threads
 * on one L3 cache and all others on another, a fight without a frame limit has 6% more frames a second, and the game's
 * threads take 15% less processor time (docs/DRAGOON.md, "The real game").
 *
 * Only with at least CORES cores at two caches, if the program may use every processor (taskset and containers are left
 * alone), and without rollback, whose copies of memory have not been measured this way. SSBU_CORES=0 turns it off. */
#define _GNU_SOURCE
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "cores.h"
#include "../one_cache.h"

#define CORES 6
#define CACHES 32

extern int rb_on;   /* (hle_rb_core.c, decided before main) */

typedef struct Cache { cpu_set_t cpus; int cores; long size, speed; } Cache;
static cpu_set_t all, game, others;
static int apart;

/* A file of /sys/devices/system/cpu/cpu<n>/, or "". */
static const char *about(int cpu, const char *what, char *buf, size_t n) {
    char path[128];
    snprintf(path, sizeof path, "/sys/devices/system/cpu/cpu%d/%s", cpu, what);
    FILE *f = fopen(path, "r");
    if (!f || !fgets(buf, (int)n, f)) buf[0] = 0;
    if (f) fclose(f);
    return buf;
}

/* "0-7,16-23" */
static void read_list(const char *s, cpu_set_t *set) {
    CPU_ZERO(set);
    while (*s >= '0' && *s <= '9') {
        char *end;
        long from = strtol(s, &end, 10), to = *end == '-' ? strtol(end + 1, &end, 10) : from;
        for (long i = from; i <= to && i < CPU_SETSIZE; i++) CPU_SET((int)i, set);
        s = *end == ',' ? end + 1 : end;
    }
}

/* The game gets the larger cache (the processors with more of it on one half), or else the half with the faster core. */
static int better(const Cache *a, const Cache *b) { return a->size != b->size ? a->size > b->size : a->speed > b->speed; }

void rt_cores_start(void) {
    one_cache_hold();
    if (one_cache_held()) return;
    const char *on = getenv("SSBU_CORES");
    if (on && !strcmp(on, "0")) return;
    if (rb_on || sched_getaffinity(0, sizeof all, &all) || CPU_COUNT(&all) != sysconf(_SC_NPROCESSORS_ONLN)) return;
    Cache caches[CACHES];
    int n = 0, large = 0;
    char text[512];
    for (int cpu = 0; cpu < CPU_SETSIZE; cpu++) {
        if (!CPU_ISSET(cpu, &all)) continue;
        cpu_set_t cpus;
        read_list(about(cpu, "cache/index3/shared_cpu_list", text, sizeof text), &cpus);
        if (!CPU_ISSET(cpu, &cpus)) return;   /* (no L3 cache here, or nothing known of it) */
        int i = 0;
        while (i < n && !CPU_EQUAL(&caches[i].cpus, &cpus)) i++;
        if (i == CACHES) return;
        if (i == n) caches[n++] = (Cache){cpus, 0, atol(about(cpu, "cache/index3/size", text, sizeof text)), 0};
        if (atoi(about(cpu, "topology/thread_siblings_list", text, sizeof text)) == cpu) caches[i].cores++;
        long speed = atol(about(cpu, "cpufreq/amd_pstate_prefcore_ranking", text, sizeof text));
        if (!speed) speed = atol(about(cpu, "cpufreq/cpuinfo_max_freq", text, sizeof text));
        if (speed > caches[i].speed) caches[i].speed = speed;
    }
    const Cache *best = NULL;
    for (int i = 0; i < n; i++) {
        if (caches[i].cores < CORES) continue;
        large++;
        if (!best || better(&caches[i], best)) best = &caches[i];
    }
    if (large < 2) return;
    game = best->cpus;
    CPU_XOR(&others, &all, &game);
    apart = 1;
    fprintf(stderr, "[cores] the game's threads on %d of %d processors, which share an L3 cache; the others on the rest (SSBU_CORES=0: off)\n",
            CPU_COUNT(&game), CPU_COUNT(&all));
    rt_cores_other();
}

static void run_on(const cpu_set_t *set) { if (apart) sched_setaffinity(0, sizeof *set, set); }
void rt_cores_game(void) { if (one_cache_held()) one_cache_pin_thread(); else run_on(&game); }
void rt_cores_other(void) { if (one_cache_held()) one_cache_pin_thread(); else run_on(&others); }
void rt_cores_any(void) { if (one_cache_held()) one_cache_any(); else run_on(&all); }
