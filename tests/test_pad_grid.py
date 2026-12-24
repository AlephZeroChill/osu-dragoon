"""Unit tests for the 1 kHz timestamped pad ring and scheduled 60 Hz read grid (runtime/pad_grid.h)."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


class PadGridTests(unittest.TestCase):
    def test_pad_hist_and_scheduled_grid(self):
        compiler = shutil.which('clang') or shutil.which('cc')
        if not compiler:
            self.skipTest('C compiler not installed')
        harness = r'''
#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef uint32_t u32;
typedef uint64_t u64;
typedef int32_t i32;
typedef int64_t i64;
typedef struct PadState {
    u32 connected, gc;
    u64 buttons;
    i32 lx, ly, rx, ry, lt, rt;
} PadState;

#include "pad_grid.h"

/* 1 MHz synthetic QPC (1 tick = 1 us, 1000 ticks = 1 ms). */
static const int64_t FREQ = 1000000;
static int64_t ms(double m) { return (int64_t)llround(m * 1000.0); }

static PadState make_pad(u64 btn, i32 lx, i32 ly, i32 lt) {
    PadState p;
    memset(&p, 0, sizeof p);
    p.connected = 1;
    p.gc = 1;
    p.buttons = btn;
    p.lx = lx;
    p.ly = ly;
    p.lt = lt;
    return p;
}

static void test_ring_lookup_and_wrap(void) {
    PadHist h;
    memset(&h, 0, sizeof h);
    /* Push 600 samples at 1 ms intervals (wraps 256-entry ring more than twice). */
    for (int t = 1; t <= 600; t++) {
        PadState p = make_pad((u64)t, t * 10, -t * 10, t);
        pad_hist_push(&h, ms(t), &p);
    }
    PadState out;
    int64_t sq = 0;
    /* Exact lookup inside ring (t = 500.5 ms -> gets 500 ms sample). */
    assert(pad_hist_at(&h, ms(500.5), &out, &sq) == 1);
    assert(sq == ms(500) && out.buttons == 500 && out.lx == 5000 && out.lt == 500);
    /* Future target -> newest sample (600 ms). */
    assert(pad_hist_at(&h, ms(610.0), &out, &sq) == 1);
    assert(sq == ms(600) && out.buttons == 600);
    /* target <= 0 -> newest sample. */
    assert(pad_hist_at(&h, 0, &out, &sq) == 1);
    assert(sq == ms(600) && out.buttons == 600);
    /* Older than oldest in ring (oldest is 345 ms) -> falls back to latest (600 ms). */
    assert(pad_hist_at(&h, ms(200.0), &out, &sq) == 1);
    assert(sq == ms(600) && out.buttons == 600);
}

static void test_steady_60hz(void) {
    PadHist h;
    PadGrid g;
    memset(&h, 0, sizeof h);
    pad_grid_reset(&g, FREQ);
    double period = 1000.0 / 60.0;
    int pushed = 0;
    for (int f = 1; f <= 120; f++) {
        double due = f * period;
        double now = due + 0.6;
        while (pushed < (int)now) {
            pushed++;
            PadState p = make_pad(0, 0, 0, 0);
            pad_hist_push(&h, ms(pushed), &p);
        }
        int64_t tgt = pad_grid_step(&g, ms(now), ms(due), (uint64_t)f, 0, 0, 1);
        PadState out;
        int64_t sq = 0;
        assert(pad_hist_at(&h, tgt, &out, &sq) == 1);
        pad_grid_note_sample(&g, sq, 1);
        /* Duplicate call in the same frame_gen must return exact same target and not double count. */
        int64_t tgt2 = pad_grid_step(&g, ms(now + 0.2), ms(due), (uint64_t)f, 0, 0, 1);
        assert(tgt2 == tgt);
    }
    assert(g.frames == 120);
    assert(g.on_time == 120);
    assert(g.from_history == 0);
    assert(g.far_late == 0);
    assert(g.off_grid == 0);
}

static void test_rollback_catchup_preserves_3f_shorthop_and_stick(void) {
    /* 3-frame short-hop (Jump + full right stick) held from 166.0 ms to 215.5 ms (~49.5 ms).
     * Frame 10 due = 166.67, Frame 11 due = 183.33 (12 ms rollback catch-up -> arrives at 195.8 ms!),
     * Frame 12 due = 200.00 (arrives on time at 200.6 ms), Frame 13 due = 216.67 (released!). */
    PadHist h;
    PadGrid g;
    memset(&h, 0, sizeof h);
    pad_grid_reset(&g, FREQ);
    double period = 1000.0 / 60.0;
    int pushed = 0;
    int jump_frames = 0, stick_frames = 0;
    for (int f = 1; f <= 20; f++) {
        double due = f * period;
        double now = due + (f == 11 ? 12.5 : 0.6);
        while (pushed < (int)ceil(now)) {
            pushed++;
            int down = (pushed >= 166 && pushed <= 215);
            PadState p = make_pad(down ? 4 : 0, down ? 32767 : 0, 0, 0);
            pad_hist_push(&h, ms(pushed), &p);
        }
        int64_t tgt = pad_grid_step(&g, ms(now), ms(due), (uint64_t)f, 0, 0, 1);
        PadState out;
        int64_t sq = 0;
        assert(pad_hist_at(&h, tgt, &out, &sq) == 1);
        pad_grid_note_sample(&g, sq, 1);
        if (out.buttons & 4) jump_frames++;
        if (out.lx == 32767) stick_frames++;
        /* Buttons and stick must always stay paired on every frame. */
        assert(((out.buttons & 4) != 0) == (out.lx == 32767));
    }
    assert(jump_frames == 3);
    assert(stick_frames == 3);
    assert(g.from_history == 1);
    assert(g.off_grid == 0);
    assert(g.max_gap_ms < 18.5);
}

static void test_28ms_hitch_crossing_vsync_catches_short_tap(void) {
    /* A 25 ms tap (70..95 ms) happens while Frame 5 (due 83.33 ms) stalls 28 ms until 111.3 ms
     * (crossing Frame 6's vsync at 100.0 ms). Frame 6 then runs immediately at 113.0 ms, and
     * Frame 7 returns on time at 117.3 ms. Without scheduled history, the tap is completely lost. */
    PadHist h;
    PadGrid g;
    memset(&h, 0, sizeof h);
    pad_grid_reset(&g, FREQ);
    double period = 1000.0 / 60.0;
    int pushed = 0;
    int seen_tap = 0;
    for (int f = 1; f <= 12; f++) {
        double due = f * period;
        double now = due + 0.6;
        double vi_due = due;
        if (f == 5) {
            now = 111.3;
            vi_due = 6 * period;   /* vsync already advanced to frame 6 during the 28 ms stall */
        } else if (f == 6) {
            now = 113.0;
            vi_due = 6 * period;
        }
        while (pushed < (int)ceil(now)) {
            pushed++;
            int down = (pushed >= 70 && pushed <= 95);
            PadState p = make_pad(down ? 1 : 0, down ? -32767 : 0, 0, 0);
            pad_hist_push(&h, ms(pushed), &p);
        }
        int64_t tgt = pad_grid_step(&g, ms(now), ms(vi_due), (uint64_t)f, 0, 0, 1);
        PadState out;
        int64_t sq = 0;
        assert(pad_hist_at(&h, tgt, &out, &sq) == 1);
        pad_grid_note_sample(&g, sq, 1);
        if (out.buttons & 1) {
            assert(f == 5 && out.lx == -32767);
            seen_tap++;
        }
    }
    assert(seen_tap == 1);
    assert(g.from_history == 2);
    assert(g.off_grid == 0);
}

static void test_far_late_cap_and_monotonic_clamp(void) {
    PadHist h;
    PadGrid g;
    memset(&h, 0, sizeof h);
    pad_grid_reset(&g, FREQ);
    double period = 1000.0 / 60.0;
    int pushed = 0;
    int64_t prev_sq = 0;
    for (int f = 1; f <= 15; f++) {
        double due = (f < 5 ? f : f + 15) * period;   /* 250 ms stall at frame 5 */
        double now = due + 0.5;
        while (pushed < (int)ceil(now)) {
            pushed++;
            PadState p = make_pad((u64)pushed, 0, 0, 0);
            pad_hist_push(&h, ms(pushed), &p);
        }
        int64_t tgt = pad_grid_step(&g, ms(now), ms(due), (uint64_t)f, 0, 0, 1);
        PadState out;
        int64_t sq = 0;
        assert(pad_hist_at(&h, tgt, &out, &sq) == 1);
        pad_grid_note_sample(&g, sq, 1);
        assert(sq >= prev_sq);
        prev_sq = sq;
    }
    assert(g.far_late == 1);
    /* Now verify monotonic clamp directly: if vi_due jumps backward before last_data_qpc, clamp holds. */
    int64_t before = g.last_data_qpc;
    int64_t tgt = pad_grid_step(&g, before - ms(5.0), before - ms(5.0), 999, 0, 0, 1);
    assert(tgt >= before);
    assert(g.clamped >= 1);
}

static void test_slow_pc_cap(void) {
    /* Chronically slow 45 FPS machine (22.22 ms per frame): after PAD_GRID_MAX_STREAK consecutive
     * >1-frame-behind frames, grid snaps to live instead of drifting deeper into the past. */
    PadHist h;
    PadGrid g;
    memset(&h, 0, sizeof h);
    pad_grid_reset(&g, FREQ);
    int pushed = 0;
    for (int f = 1; f <= 45; f++) {
        double now = f * 22.22;
        while (pushed < (int)ceil(now)) {
            pushed++;
            PadState p = make_pad(0, 0, 0, 0);
            pad_hist_push(&h, ms(pushed), &p);
        }
        int64_t tgt = pad_grid_step(&g, ms(now), ms(now), (uint64_t)f, 0, 0, 1);
        PadState out;
        int64_t sq = 0;
        assert(pad_hist_at(&h, tgt, &out, &sq) == 1);
        pad_grid_note_sample(&g, sq, 1);
        assert((ms(now) - tgt) <= ms(PAD_GRID_MAX_AGE_MS + 1.0));
    }
    assert(g.far_late >= 1);
}

static void test_timesync_stretch_and_explicit_skip(void) {
    PadHist h;
    PadGrid g;
    memset(&h, 0, sizeof h);
    pad_grid_reset(&g, FREQ);
    double period = 1000.0 / 60.0;
    double stretch_ms = 0.0;
    uint64_t skips = 0;
    int pushed = 0;
    for (int f = 1; f <= 30; f++) {
        if (f >= 5 && f <= 14) stretch_ms += 1.5;   /* +1.5 ms/frame continuous time sync */
        if (f == 20) skips += 1;                    /* 1 explicit rb_vsync_skip */
        double due = (f + (double)skips) * period + stretch_ms;
        double now = due + 0.5;
        while (pushed < (int)ceil(now)) {
            pushed++;
            PadState p = make_pad(0, 0, 0, 0);
            pad_hist_push(&h, ms(pushed), &p);
        }
        int64_t tgt = pad_grid_step(&g, ms(now), ms(due), (uint64_t)f, ms(stretch_ms), skips, 1);
        PadState out;
        int64_t sq = 0;
        assert(pad_hist_at(&h, tgt, &out, &sq) == 1);
        pad_grid_note_sample(&g, sq, 1);
    }
    assert(g.from_history == 0);
    assert(g.far_late == 0);
    assert(g.on_time == 30);
}

static void test_steady_save_offset_and_phase_glide(void) {
    /* Online fight where rb_save() runs 5 ms after vi_due every frame, followed by a permanent
     * +10 ms phase shift (e.g. a brief net wait): must stay on-time with 0 ms added lag before
     * the shift, and smoothly glide back to on-time (~1 ms/frame, 0 off-grid) after the shift. */
    PadHist h;
    PadGrid g;
    memset(&h, 0, sizeof h);
    pad_grid_reset(&g, FREQ);
    double period = 1000.0 / 60.0;
    int pushed = 0;
    for (int f = 1; f <= 80; f++) {
        double due = f * period;
        double shift = f >= 20 ? 10.0 : 0.0;
        double now = due + 5.0 + shift;
        while (pushed < (int)ceil(now)) {
            pushed++;
            PadState p = make_pad(0, 0, 0, 0);
            pad_hist_push(&h, ms(pushed), &p);
        }
        int64_t tgt = pad_grid_step(&g, ms(now), ms(due), (uint64_t)f, 0, 0, 1);
        PadState out;
        int64_t sq = 0;
        assert(pad_hist_at(&h, tgt, &out, &sq) == 1);
        pad_grid_note_sample(&g, sq, 1);
        if (f == 19) assert(g.from_history == 0);   /* steady 5 ms save offset never enters history */
    }
    /* After gliding back over ~15 frames, the remaining ~45 frames must be on-time with 0 off-grid. */
    assert(g.from_history <= 20);
    assert(g.on_time >= 60);
    assert(g.off_grid == 0);
}

int main(void) {
    test_ring_lookup_and_wrap();
    test_steady_60hz();
    test_rollback_catchup_preserves_3f_shorthop_and_stick();
    test_28ms_hitch_crossing_vsync_catches_short_tap();
    test_far_late_cap_and_monotonic_clamp();
    test_slow_pc_cap();
    test_timesync_stretch_and_explicit_skip();
    test_steady_save_offset_and_phase_glide();
    printf("all pad_grid tests passed\n");
    return 0;
}
'''
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / 'pad_grid_test.c'
            exe = Path(tmp) / ('pad_grid_test.exe' if os.name == 'nt' else 'pad_grid_test')
            src.write_text(harness)
            build = subprocess.run(
                [compiler, '-std=c11', '-Wall', '-Wextra', '-Werror', '-I', str(ROOT / 'runtime'),
                 str(src), '-lm', '-o', str(exe)],
                capture_output=True, text=True)
            if build.returncode:
                self.fail(f'compile failed:\n{build.stdout}{build.stderr}')
            run = subprocess.run([str(exe)], capture_output=True, text=True)
            if run.returncode:
                self.fail(f'test failed ({run.returncode}):\n{run.stdout}{run.stderr}')
            self.assertIn('all pad_grid tests passed', run.stdout)

    def test_runtime_wiring(self):
        hid = (ROOT / 'runtime/hle_hid.c').read_text(encoding='utf-8')
        pad = (ROOT / 'runtime/hle_pad.c').read_text(encoding='utf-8')
        vi = (ROOT / 'runtime/ipc_vi.c').read_text(encoding='utf-8')
        self.assertIn('pad_get_at(', hid)
        self.assertIn('SSBU_INPUT_GRID', hid)
        self.assertIn('pad_hist_push(', pad)
        self.assertIn('pad_get_at(', pad)
        self.assertIn('vi_real_frame_gen(', vi)
        self.assertIn('vi_frame_due_qpc(', vi)
        self.assertLess(vi.index('int not_drawn = !fast && vi_ready_skip();'),
                        vi.index('double_refresh();', vi.index('vsync_thread(')))


if __name__ == '__main__':
    unittest.main()
