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

#ifdef __cplusplus
}
#endif
