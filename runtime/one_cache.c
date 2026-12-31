/* Single-L3-cache (CCD) pinning (ported from Drawcia's OneCache). */
#define _GNU_SOURCE
#include "one_cache.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef __linux__
#include <dirent.h>
#include <sched.h>
#include <time.h>
#include <unistd.h>

#define OC_FEWEST_CORES 6
#define OC_WORTH_MOVING 0.15
#define OC_MAX_CACHES 32
#define OC_MAX_CPUS 1024

typedef struct OcCache {
    char name[128];
    cpu_set_t set;
    int cpus[OC_MAX_CPUS];
    int ncpus;
    int phys_cores;
    double busy;
} OcCache;

static OcCache oc_caches[OC_MAX_CACHES];
static int oc_ncaches;
static cpu_set_t oc_before;
static int oc_held_idx;
static volatile int oc_is_held;
static int oc_inited;
static double oc_own, oc_since;

static void read_first_line(const char *path, char *buf, size_t n) {
    buf[0] = 0;
    FILE *f = fopen(path, "r");
    if (!f) return;
    if (fgets(buf, (int)n, f)) {
        size_t len = strlen(buf);
        while (len && (buf[len - 1] == '\n' || buf[len - 1] == '\r')) buf[--len] = 0;
    }
    fclose(f);
}

static double clock_seconds(clockid_t clk) {
    struct timespec ts;
    if (clock_gettime(clk, &ts) != 0) return 0.0;
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

static void read_cpu_busy(double busy[OC_MAX_CPUS]) {
    static double tick;
    if (tick == 0.0) {
        long clk = sysconf(_SC_CLK_TCK);
        tick = clk > 0 ? 1.0 / (double)clk : 0.01;
    }
    memset(busy, 0, sizeof(double) * OC_MAX_CPUS);
    FILE *f = fopen("/proc/stat", "r");
    if (!f) return;
    char line[512];
    while (fgets(line, sizeof line, f)) {
        if (strncmp(line, "cpu", 3) != 0) break;
        if (line[3] == ' ') continue;
        int cpu = -1;
        unsigned long long user = 0, nice = 0, sys = 0, idle = 0, iowait = 0, irq = 0, softirq = 0;
        if (sscanf(line + 3, "%d %llu %llu %llu %llu %llu %llu %llu",
                   &cpu, &user, &nice, &sys, &idle, &iowait, &irq, &softirq) >= 4 &&
            cpu >= 0 && cpu < OC_MAX_CPUS) {
            busy[cpu] = (double)(user + nice + sys + irq + softirq) * tick;
        }
    }
    fclose(f);
}

static void oc_count(void) {
    double busy[OC_MAX_CPUS];
    read_cpu_busy(busy);
    for (int i = 0; i < oc_ncaches; i++) {
        double sum = 0.0;
        for (int k = 0; k < oc_caches[i].ncpus; k++) {
            int cpu = oc_caches[i].cpus[k];
            if (cpu >= 0 && cpu < OC_MAX_CPUS) sum += busy[cpu];
        }
        oc_caches[i].busy = sum;
    }
    oc_own = clock_seconds(CLOCK_PROCESS_CPUTIME_ID);
    oc_since = clock_seconds(CLOCK_MONOTONIC);
}

static int oc_quietest(void) {
    int best = 0;
    for (int i = 1; i < oc_ncaches; i++)
        if (oc_caches[i].busy < oc_caches[best].busy) best = i;
    return best;
}

/* Apply `to` to process threads; if `only_from` is non-NULL, skip threads that opted out (e.g. Dragoon workers). */
static void oc_allow(const cpu_set_t *to, const cpu_set_t *only_from) {
    DIR *d = opendir("/proc/self/task");
    if (!d) {
        sched_setaffinity(0, sizeof *to, to);
        return;
    }
    struct dirent *de;
    while ((de = readdir(d))) {
        int tid = atoi(de->d_name);
        if (tid <= 0) continue;
        if (only_from) {
            cpu_set_t cur;
            if (sched_getaffinity(tid, sizeof cur, &cur) == 0 && !CPU_EQUAL(&cur, only_from)) continue;
        }
        sched_setaffinity(tid, sizeof *to, to);
    }
    closedir(d);
}

static void oc_init(void) {
    if (oc_inited) return;
    oc_inited = 1;
    const char *off = getenv("SSBU_ONE_CACHE");
    if (off && *off == '0') return;
    if (sched_getaffinity(0, sizeof oc_before, &oc_before) != 0) return;

    for (int cpu = 0; cpu < CPU_SETSIZE && cpu < OC_MAX_CPUS; cpu++) {
        if (!CPU_ISSET(cpu, &oc_before)) continue;
        char path[160], list[128], sib[128];
        snprintf(path, sizeof path, "/sys/devices/system/cpu/cpu%d/cache/index3/shared_cpu_list", cpu);
        read_first_line(path, list, sizeof list);
        if (!list[0]) continue;
        int idx = -1;
        for (int i = 0; i < oc_ncaches; i++)
            if (!strcmp(oc_caches[i].name, list)) { idx = i; break; }
        if (idx < 0) {
            if (oc_ncaches >= OC_MAX_CACHES) continue;
            idx = oc_ncaches++;
            memset(&oc_caches[idx], 0, sizeof oc_caches[idx]);
            snprintf(oc_caches[idx].name, sizeof oc_caches[idx].name, "%s", list);
            CPU_ZERO(&oc_caches[idx].set);
        }
        CPU_SET(cpu, &oc_caches[idx].set);
        if (oc_caches[idx].ncpus < OC_MAX_CPUS) oc_caches[idx].cpus[oc_caches[idx].ncpus++] = cpu;
        snprintf(path, sizeof path, "/sys/devices/system/cpu/cpu%d/topology/thread_siblings_list", cpu);
        read_first_line(path, sib, sizeof sib);
        if (sib[0] && atoi(sib) == cpu) oc_caches[idx].phys_cores++;
    }

    int keep = 0;
    for (int i = 0; i < oc_ncaches; i++) {
        if (oc_caches[i].phys_cores >= OC_FEWEST_CORES) {
            if (keep != i) oc_caches[keep] = oc_caches[i];
            keep++;
        }
    }
    oc_ncaches = keep;
    if (oc_ncaches < 2) oc_ncaches = 0;
}

void one_cache_hold(void) {
    oc_init();
    if (oc_ncaches < 2 || oc_is_held) return;
    oc_count();
    oc_held_idx = oc_quietest();
    oc_is_held = 1;
    oc_allow(&oc_caches[oc_held_idx].set, NULL);
    fprintf(stderr, "[one_cache] keeping game threads on L3 cache %s (%d logical CPUs, %d cores; SSBU_ONE_CACHE=0: off)\n",
            oc_caches[oc_held_idx].name, oc_caches[oc_held_idx].ncpus, oc_caches[oc_held_idx].phys_cores);
}

void one_cache_review(void) {
    if (!oc_is_held || oc_ncaches < 2) return;
    double prev_busy[OC_MAX_CACHES];
    for (int i = 0; i < oc_ncaches; i++) prev_busy[i] = oc_caches[i].busy;
    double own_then = oc_own, since = oc_since;
    oc_count();
    double secs = oc_since - since;
    if (secs < 0.01) secs = 0.01;
    for (int i = 0; i < oc_ncaches; i++) {
        double own_delta = (i == oc_held_idx) ? (oc_own - own_then) : 0.0;
        oc_caches[i].busy = (oc_caches[i].busy - prev_busy[i] - own_delta) / secs;
    }
    int best = oc_quietest();
    double here = oc_caches[oc_held_idx].busy, there = oc_caches[best].busy;
    if (best != oc_held_idx && here - there > OC_WORTH_MOVING) {
        cpu_set_t prev_set = oc_caches[oc_held_idx].set;
        oc_held_idx = best;
        oc_allow(&oc_caches[oc_held_idx].set, &prev_set);
        fprintf(stderr, "[one_cache] moved to L3 cache %s (other load %.2f vs %.2f)\n",
                oc_caches[best].name, there, here);
    }
}

void one_cache_release(void) {
    if (!oc_is_held) return;
    oc_is_held = 0;
    oc_allow(&oc_before, NULL);
}

void one_cache_pin_thread(void) {
    if (oc_is_held) sched_setaffinity(0, sizeof oc_caches[oc_held_idx].set, &oc_caches[oc_held_idx].set);
}

void one_cache_any(void) {
    if (oc_is_held) sched_setaffinity(0, sizeof oc_before, &oc_before);
}

int one_cache_held(void) { return oc_is_held; }

#elif defined(_WIN32)
#include <windows.h>
#if defined(_MSC_VER) && !defined(__clang__)
#include <intrin.h>
static int oc_popcount(DWORD_PTR m) { return (int)__popcnt64((unsigned long long)m); }
#else
static int oc_popcount(DWORD_PTR m) { return __builtin_popcountll((unsigned long long)m); }
#endif

static DWORD_PTR oc_mask, oc_before_mask;
static volatile int oc_is_held;

void one_cache_hold(void) {
    const char *off = getenv("SSBU_ONE_CACHE");
    if ((off && *off == '0') || oc_is_held) return;
    DWORD_PTR proc = 0, sys = 0;
    if (!GetProcessAffinityMask(GetCurrentProcess(), &proc, &sys)) return;
    oc_before_mask = proc;
    DWORD len = 0;
    GetLogicalProcessorInformationEx(RelationCache, NULL, &len);
    if (!len) return;
    SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX *buf = malloc(len);
    if (!buf) return;
    if (GetLogicalProcessorInformationEx(RelationCache, buf, &len)) {
        DWORD_PTR masks[32];
        int n = 0;
        for (BYTE *p = (BYTE *)buf; p < (BYTE *)buf + len; p += ((SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX *)p)->Size) {
            SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX *info = (SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX *)p;
            if (info->Relationship != RelationCache || info->Cache.Level != 3) continue;
            DWORD_PTR m = info->Cache.GroupMask.Mask & proc;
            int bits = oc_popcount(m);
            if (bits < 6) continue;
            int dup = 0;
            for (int i = 0; i < n; i++) if (masks[i] == m) { dup = 1; break; }
            if (!dup && n < 32) masks[n++] = m;
        }
        if (n >= 2) {
            oc_mask = masks[0];
            oc_is_held = 1;
            SetProcessAffinityMask(GetCurrentProcess(), oc_mask);
            fprintf(stderr, "[one_cache] keeping game on L3 cache mask %#llx (%d caches; SSBU_ONE_CACHE=0: off)\n",
                    (unsigned long long)oc_mask, n);
        }
    }
    free(buf);
}

void one_cache_review(void) {}
void one_cache_release(void) {
    if (!oc_is_held) return;
    oc_is_held = 0;
    SetProcessAffinityMask(GetCurrentProcess(), oc_before_mask);
}
void one_cache_pin_thread(void) { if (oc_is_held) SetThreadAffinityMask(GetCurrentThread(), oc_mask); }
void one_cache_any(void) { if (oc_is_held) SetThreadAffinityMask(GetCurrentThread(), oc_before_mask); }
int one_cache_held(void) { return oc_is_held; }

#else
void one_cache_hold(void) {}
void one_cache_review(void) {}
void one_cache_release(void) {}
void one_cache_pin_thread(void) {}
void one_cache_any(void) {}
int one_cache_held(void) { return 0; }
#endif
