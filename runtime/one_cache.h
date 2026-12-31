/* Single-L3-cache (CCD) pinning for multi-CCD processors (ported from Drawcia's OneCache).
 * Keeps guest cores, rollback copy threads, and GPU/host threads on one shared L3 cache
 * while leaving Dragoon's background precompile workers free to use all CPUs.
 * Opt out with SSBU_ONE_CACHE=0. */
#pragma once
#ifdef __cplusplus
extern "C" {
#endif

void one_cache_hold(void);
void one_cache_review(void);
void one_cache_release(void);
void one_cache_pin_thread(void);
void one_cache_any(void);
int one_cache_held(void);

/* Generic OS power/latency hints for bursty latency-critical threads (guest cores, GPU, vsync,
 * timers, rollback workers) that sleep between frames and need immediate wakeup speed without
 * busy-spinning. timer_thread=1 also tightens timer slack where supported.
 * Opt out with SSBU_POWER_HINTS=0. */
void rt_thread_hint_latency(int timer_thread);

#ifdef __cplusplus
}
#endif
