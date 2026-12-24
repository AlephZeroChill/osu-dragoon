/* Timestamped 1 kHz pad history and scheduled 60 Hz read grid (pure C, no OS/SDL dependencies).
 *
 * The input thread (hle_pad.c) polls controllers every 1 ms and pushes timestamped snapshots into a
 * per-slot ring buffer (PadHist). Each real game frame samples at its scheduled 60 Hz display grid
 * instant (PadGrid) rather than whenever the CPU arrived after a rollback catch-up or micro-hitch,
 * preserving exact button, stick, trigger, and hold-length cadence across brief stalls.
 *
 * Two safety guards keep the grid bounded:
 *   1. Monotonic clamp: never sample an earlier data timestamp than the previous real frame.
 *   2. Slow-PC / far-late cap: if a hitch exceeds PAD_GRID_MAX_AGE_MS (200 ms) or the game stays
 *      more than 1 frame behind real time for > PAD_GRID_MAX_STREAK (24) consecutive frames, snap
 *      back to live ("now") so a chronically slow machine does not play far in the past. */
#pragma once
#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifndef PAD_HIST_N
#define PAD_HIST_N 256   /* power of two: ~256 ms of 1 kHz samples */
#endif
#define PAD_GRID_MAX_AGE_MS 200.0
#define PAD_GRID_MAX_STREAK 24
#define PAD_GRID_ON_TIME_MS 4.0
#define PAD_GRID_GLIDE_AFTER 8
#define PAD_GRID_GLIDE_STEP_MS 1.0
#define PAD_GRID_LOCK_STEP_MS 0.5
#define PAD_GRID_OFF_TOL_MS 3.0

typedef struct PadHistEntry {
    int64_t qpc;
    PadState state;
} PadHistEntry;

typedef struct PadHist {
    PadHistEntry ring[PAD_HIST_N];
    uint32_t head;   /* monotonic count of samples written */
} PadHist;

static inline void pad_hist_push(PadHist *h, int64_t qpc, const PadState *state) {
    PadHistEntry *e = &h->ring[h->head & (PAD_HIST_N - 1)];
    e->qpc = qpc;
    e->state = *state;
    h->head++;
}

/* Return the newest sample with entry.qpc <= target_qpc.
 * If target_qpc <= 0 or target_qpc is older than the oldest sample in the ring, fall back to the
 * newest sample. Returns 1 if a sample existed in the ring, 0 if empty. */
static inline int pad_hist_at(const PadHist *h, int64_t target_qpc, PadState *out, int64_t *sample_qpc) {
    if (h->head == 0) return 0;
    const PadHistEntry *latest = &h->ring[(h->head - 1) & (PAD_HIST_N - 1)];
    if (target_qpc <= 0 || latest->qpc <= target_qpc) {
        *out = latest->state;
        if (sample_qpc) *sample_qpc = latest->qpc;
        return 1;
    }
    uint32_t avail = h->head < PAD_HIST_N ? h->head : PAD_HIST_N;
    for (uint32_t k = 1; k < avail; k++) {
        const PadHistEntry *e = &h->ring[(h->head - 1 - k) & (PAD_HIST_N - 1)];
        if (e->qpc <= target_qpc) {
            *out = e->state;
            if (sample_qpc) *sample_qpc = e->qpc;
            return 1;
        }
    }
    /* Older than the entire ring: fall back to latest rather than stale ancient state. */
    *out = latest->state;
    if (sample_qpc) *sample_qpc = latest->qpc;
    return 1;
}

typedef struct PadGrid {
    int active;
    int64_t freq;
    int64_t grid_qpc;          /* scheduled read instant of the current real frame */
    int64_t target_qpc;        /* monotonic-clamped target for the current real frame */
    int64_t last_data_qpc;     /* newest sample timestamp returned so far (monotonic clamp) */
    int64_t last_stretch_qpc;  /* cumulative display time-sync stretch last seen */
    uint64_t last_skip_count;  /* discrete skipped refreshes last seen */
    uint64_t last_frame_gen;   /* real-frame generation of the current frame */
    int catchup_streak;        /* consecutive real frames sampled > 1 frame behind now */
    int behind_streak;         /* consecutive real frames sampled > on_time_tol behind now */
    int mult_last;
    /* Per-fight cadence telemetry */
    long long frames;
    long long on_time;
    long long from_history;
    long long far_late;
    long long clamped;
    long long off_grid;
    double max_gap_ms;
    double max_late_ms;
    int64_t prev_sample_qpc;
    int sample_noted;          /* telemetry already updated for this frame_gen */
} PadGrid;

static inline void pad_grid_reset_stats(PadGrid *g) {
    g->frames = 0;
    g->on_time = 0;
    g->from_history = 0;
    g->far_late = 0;
    g->clamped = 0;
    g->off_grid = 0;
    g->max_gap_ms = 0.0;
    g->max_late_ms = 0.0;
    g->prev_sample_qpc = 0;
}

static inline void pad_grid_reset(PadGrid *g, int64_t freq) {
    memset(g, 0, sizeof *g);
    g->freq = freq > 0 ? freq : 1;
    g->mult_last = 1;
}

/* Compute the scheduled target QPC timestamp for the real frame `frame_gen`.
 * Multiple calls with the same `frame_gen` return the cached `g->target_qpc` untouched. */
static inline int64_t pad_grid_step(PadGrid *g, int64_t now_qpc, int64_t vi_due_qpc, uint64_t frame_gen,
                                    int64_t stretch_total_qpc, uint64_t skip_count, int mult) {
    if (mult < 1) mult = 1;
    if (g->active && frame_gen == g->last_frame_gen) return g->target_qpc;

    int64_t freq = g->freq > 0 ? g->freq : 1;
    int64_t period = freq / (60LL * mult);
    if (period < 1) period = 1;
    int64_t max_age = (int64_t)((double)freq * PAD_GRID_MAX_AGE_MS / 1000.0);
    int64_t on_time_tol = (int64_t)((double)freq * PAD_GRID_ON_TIME_MS / 1000.0);
    int64_t glide_step = (int64_t)((double)freq * PAD_GRID_GLIDE_STEP_MS / 1000.0);
    int64_t lock_step = (int64_t)((double)freq * PAD_GRID_LOCK_STEP_MS / 1000.0);
    if (glide_step < 1) glide_step = 1;
    if (lock_step < 1) lock_step = 1;

    int snapped_far_late = 0;
    int used_history = 0;
    double late_ms = 0.0;

    if (!g->active || mult != g->mult_last) {
        /* Anchor to the actual pad-read instant (after show() + rb_save()), not raw vi_due_qpc,
         * so steady online frames start at 0 ms lag instead of a constant save-time offset. */
        g->grid_qpc = now_qpc;
        g->last_stretch_qpc = stretch_total_qpc;
        g->last_skip_count = skip_count;
        g->catchup_streak = 0;
        g->behind_streak = 0;
        g->mult_last = mult;
        g->active = 1;
        g->on_time++;
    } else {
        int64_t delta_stretch = stretch_total_qpc - g->last_stretch_qpc;
        g->last_stretch_qpc = stretch_total_qpc;
        uint64_t delta_skips = skip_count >= g->last_skip_count ? (skip_count - g->last_skip_count) : 0;
        g->last_skip_count = skip_count;

        int64_t candidate = g->grid_qpc + period + delta_stretch;
        if (delta_skips > 0 && delta_skips <= 12) candidate += (int64_t)delta_skips * period;

        int64_t lag = now_qpc - candidate;
        if (delta_skips > 12 || lag > max_age) {
            g->grid_qpc = now_qpc;
            g->catchup_streak = 0;
            g->behind_streak = 0;
            snapped_far_late = 1;
        } else if (lag < 0) {
            /* Early arrival (e.g., low_latency backoff or clock jitter): cannot sample the future. */
            g->grid_qpc = now_qpc;
            g->catchup_streak = 0;
            g->behind_streak = 0;
        } else if (lag > period) {
            g->catchup_streak++;
            g->behind_streak++;
            if (g->catchup_streak > PAD_GRID_MAX_STREAK) {
                g->grid_qpc = now_qpc;
                g->catchup_streak = 0;
                g->behind_streak = 0;
                snapped_far_late = 1;
            } else {
                g->grid_qpc = candidate;
                used_history = 1;
                late_ms = (double)lag * 1000.0 / (double)freq;
            }
        } else {
            /* Within 1 frame of real time: catch-up streak cleared. */
            g->catchup_streak = 0;
            if (lag <= on_time_tol) {
                /* On time: gently pull toward now_qpc (<= 0.5 ms/frame) so integer period rounding
                 * or slight drift never accumulates into a permanent lag offset. */
                g->behind_streak = 0;
                int64_t pull = lag / 4;
                if (pull > lock_step) pull = lock_step;
                g->grid_qpc = candidate + pull;
            } else {
                /* 4..16.67 ms behind: transient rollback catch-up uses exact history; if a phase
                 * shift persists > PAD_GRID_GLIDE_AFTER frames, gently glide (+1 ms/frame) back
                 * toward now_qpc so we never stay stuck 10 ms in the past for a whole match. */
                g->behind_streak++;
                if (g->behind_streak > PAD_GRID_GLIDE_AFTER) {
                    int64_t step = lag < glide_step ? lag : glide_step;
                    g->grid_qpc = candidate + step;
                } else {
                    g->grid_qpc = candidate;
                }
                used_history = 1;
                late_ms = (double)(now_qpc - g->grid_qpc) * 1000.0 / (double)freq;
            }
        }

        if (snapped_far_late) g->far_late++;
        else if (used_history) {
            g->from_history++;
            if (late_ms > g->max_late_ms) g->max_late_ms = late_ms;
        } else {
            g->on_time++;
        }
    }
    (void)vi_due_qpc;

    int64_t target = g->grid_qpc;
    if (g->last_data_qpc > 0 && target < g->last_data_qpc) {
        target = g->last_data_qpc;
        g->clamped++;
    }
    g->target_qpc = target;
    g->last_frame_gen = frame_gen;
    g->sample_noted = 0;
    g->frames++;
    return target;
}

/* Record the actual sample timestamp returned by pad_hist_at() once per real frame. */
static inline void pad_grid_note_sample(PadGrid *g, int64_t sample_qpc, int mult) {
    if (sample_qpc <= 0 || g->sample_noted) return;
    g->sample_noted = 1;
    if (sample_qpc > g->last_data_qpc) g->last_data_qpc = sample_qpc;
    if (g->prev_sample_qpc > 0 && g->freq > 0) {
        if (mult < 1) mult = 1;
        double gap_ms = (double)(sample_qpc - g->prev_sample_qpc) * 1000.0 / (double)g->freq;
        double expected_ms = 1000.0 / (60.0 * (double)mult);
        if (gap_ms > g->max_gap_ms) g->max_gap_ms = gap_ms;
        if (fabs(gap_ms - expected_ms) > PAD_GRID_OFF_TOL_MS) g->off_grid++;
    }
    g->prev_sample_qpc = sample_qpc;
}
