"""Rollback on one game alone against the game's own netcode (runtime/hle_rb_solo.h, docs/TECHNICAL.md "Rollback on this
game alone") through tools/dev/rbsolotest.c, with no game: a made-up lockstep with the game's memory layout, two or three
games on it, the first with rollback and the others without. Every frame must come out the same on all of them, the first
game must not stand still where the other's inputs come within a rollback's reach, the others must not wait longer than
without it - and with a deliberate bug the test must fail. Many made-up lines at random, bad ones among them, only have
to stay in step. Built with clang-cl on Windows, clang elsewhere; skipped
without one."""
import os
import random
import re
import shutil
import subprocess
import tempfile
import unittest
from concurrent.futures import ThreadPoolExecutor

from test_rb_net import HAVE_CLANG, build


@unittest.skipUnless(HAVE_CLANG, 'needs clang-cl on Windows (deps\\llvm, or Visual Studio\'s C++ Clang tools), or clang')
class SoloTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.dir = tempfile.mkdtemp(prefix='rbsolotest ')
        cls.exe = build(cls.dir, 'rbsolotest', ['tools/dev/rbsolotest.c', 'runtime/hle_rb_net.c'])

    @classmethod
    def tearDownClass(cls):
        shutil.rmtree(cls.dir, ignore_errors=True)

    def run_one(self, *args, seed=None, extra_env=None):
        env = dict(os.environ, **({} if seed is None else {'SEED': str(seed)}), **(extra_env or {}))
        r = subprocess.run([self.exe, *map(str, args)], capture_output=True, text=True, timeout=60, env=env)
        m = re.search(r'rollbacks (\d+), stood still (\d+), the others (\d+), speed ([\d.]+) %', r.stdout)
        return r.returncode, r.stdout, m and (int(m[1]), int(m[2]), int(m[3]), float(m[4]))

    def test_in_step_and_never_waits(self):
        # one-way ms, jitter ms, loss %, the game's delay, own delay, players, clock %
        for case in ((41, 3, 0, 5, -1, 2, 0), (41, 3, 3, 5, 1, 2, 0), (5, 1, 0, 3, 0, 2, 0), (41, 3, 0, 2, 2, 2, 0),
                     (95, 8, 1, 8, -1, 2, 0), (60, 5, 0, 6, 2, 3, 0), (41, 5, 1, 5, 2, 2, .3), (41, 5, 1, 5, 2, 2, -.3)):
            with self.subTest(case=case):
                *line, clock = case
                code, out, alone = self.run_one(*line, 'lockstep', clock)
                self.assertEqual(code, 0, out)
                code, out, solo = self.run_one(*line, 'solo', clock)
                self.assertEqual(code, 0, out)
                if line[0] >= 20:   # (at 5 ms one-way with delay 3 there is room for zero rollbacks)
                    self.assertGreater(solo[0], 0, out)
                self.assertEqual(solo[1], 0, out)
                self.assertLessEqual(solo[2], alone[2] + 2, out)
                self.assertGreater(solo[3], 99.8, out)

    def test_many_lines_stay_in_step(self):
        def one(k):
            r = random.Random(k)
            way = r.choice((3, 8, 20, 30, 41, 55, 70, 95, 120, 150))
            delay = next(d for most, d in ((40, 3), (70, 4), (100, 5), (150, 6), (180, 7), (999, 8)) if 2 * way + 8 < most)
            line = (way, r.choice((0, 3, 8, 20, 45)), r.choice((0, 1, 5, 12)), delay, r.choice((-1, 0, 1, 2, 3, 5)),
                    r.choice((2, 2, 3)), 'solo', r.choice((0, .02, -.02, .1, -.1)))
            return line, self.run_one(*line, seed=k + 1)
        with ThreadPoolExecutor(max(1, (os.cpu_count() or 2) // 2)) as pool:
            for line, (code, out, _) in pool.map(one, range(150)):
                self.assertEqual(code, 0, f'{line}: {out}')

    def test_few_rollbacks_where_the_delay_leaves_room(self):
        code, out, solo = self.run_one(41, 3, 0, 5, 2, 2, 'solo')
        self.assertEqual(code, 0, out)
        self.assertLess(solo[0], 100, out)   # (324 when this game ran further ahead than its pads need)

    def test_a_bad_line_stays_in_step(self):
        for case in ((41, 60, 2, 5, -1, 2), (75, 10, 10, 5, -1, 2), (160, 10, 1, 8, 1, 2), (50, 10, 3, 5, 1, 3)):
            with self.subTest(case=case):
                code, out, _ = self.run_one(*case, 'solo')
                self.assertEqual(code, 0, out)

    def test_recurring_stalls_recover(self):
        # 72 ms one-way, 8 ms jitter, game delay 7, own delay 5, recurring opponent stalls every ~6 s (32-112 ms):
        # once pace recovers promptly (without false speed-ups), rollbacks stay well below the stuck-ahead baseline (~330).
        totals = []
        for seed in range(1, 7):
            code, out, solo = self.run_one(72, 8, 0, 7, 5, 2, 'solo', seed=seed, extra_env={'STALLS': '6:80'})
            self.assertEqual(code, 0, out)
            self.assertEqual(solo[2], 0, out)   # the other game never waits
            totals.append(solo[0])
        self.assertLess(sum(totals) / len(totals), 180, f'mean rollbacks {sum(totals)/len(totals):.1f}: {totals}')

    def test_mid_match_delay_raise_pulls_back(self):
        # Raising own delay 2 -> 6 at frame 1500 lets the 20-ack look order the right pull-back without overshooting:
        # 03f0f77 stays near ~198 rollbacks, queued turn -= delta overshoots (~230 and peer waits).
        totals = []
        for seed in range(1, 25):
            code, out, solo = self.run_one(72, 8, 0, 7, 2, 2, 'solo', seed=seed, extra_env={'MID_DELAY': '1500:6'})
            self.assertEqual(code, 0, out)
            self.assertEqual(solo[1], 0, out)
            self.assertEqual(solo[2], 0, out)
            totals.append(solo[0])
        self.assertLess(sum(totals) / len(totals), 180, f'mean rollbacks {sum(totals)/len(totals):.1f}: {totals}')

    def test_corrupted_lockstep_rtt_does_not_throttle(self):
        # Smash's in-memory lockstep RTT (+38748) can collapse to 16 ms or 0 ms across rollback loads;
        # solo_trip_update() must keep the host-side RTT estimate so solo_sync doesn't falsely throttle
        # to ~53 fps or show 0 ms on the ping overlay.
        for bad_ms in ('16.67', '0'):
            with self.subTest(bad_ms=bad_ms):
                code, out, solo = self.run_one(60, 5, 0, 6, 2, 2, 'solo', seed=7, extra_env={'CORRUPT_TRIP': bad_ms})
                self.assertEqual(code, 0, out)
                self.assertEqual(solo[1], 0, out)
                self.assertEqual(solo[2], 0, out)
                self.assertGreater(solo[3], 99.5, out)
                m = re.search(r'trip (-?\d+)', out)
                self.assertIsNotNone(m, out)
                self.assertGreater(int(m[1]), 90, out)

    def test_wire_format_round_trip(self):
        r = subprocess.run([self.exe, 'wire'], capture_output=True, text=True, timeout=30)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertIn('wire: OK', r.stdout)

    def test_four_player_host_hle_stays_smooth(self):
        # 4-player match with realistic latency/jitter/loss: host lockstep HLE must measure real RTT via
        # 0x82 ping echoes, keep all 4 games bit-identical, never starve peers, and stay at ~100% speed.
        code, out, alone = self.run_one(70, 8, 1, 8, -1, 4, 'lockstep', 0, seed=11)
        self.assertEqual(code, 0, out)
        code, out, solo = self.run_one(70, 8, 1, 8, -1, 4, 'solo', 0, seed=11)
        self.assertEqual(code, 0, out)
        self.assertIn('hle 1', out)
        m = re.search(r'pongs (\d+)', out)
        self.assertIsNotNone(m, out)
        self.assertGreater(int(m[1]), 20, out)
        self.assertEqual(solo[1], 0, out)
        self.assertLessEqual(solo[2], alone[2] + 4, out)
        self.assertGreater(solo[3], 99.5, out)

    def test_duplicate_pongs_do_not_inflate_rtt(self):
        # Duplicate/retransmitted 0x82 echoes arriving +60/+160/+300 ms late must be ignored after the
        # first reply per station so SO.trip_est matches the clean baseline rather than inflating.
        code0, out0, _ = self.run_one(80, 4, 0, 8, 5, 2, 'solo', 0, seed=5, extra_env={'DUP_PONGS': '0'})
        self.assertEqual(code0, 0, out0)
        code, out, solo = self.run_one(80, 4, 0, 8, 5, 2, 'solo', 0, seed=5, extra_env={'DUP_PONGS': '3'})
        self.assertEqual(code, 0, out)
        self.assertEqual(solo[1], 0, out)
        self.assertEqual(solo[2], 0, out)
        t0 = int(re.search(r'trip (-?\d+)', out0)[1])
        t3 = int(re.search(r'trip (-?\d+)', out)[1])
        p0 = int(re.search(r'pongs (\d+)', out0)[1])
        p3 = int(re.search(r'pongs (\d+)', out)[1])
        self.assertEqual(t3, t0, f'duplicate pongs changed trip_est ({t0} -> {t3}): {out}')
        self.assertEqual(p3, p0, f'duplicate pongs were counted multiple times ({p0} -> {p3}): {out}')

    def test_high_jitter_adapts_cushion_for_peer(self):
        # Under heavy one-way jitter (45 ms), jitter-aware eff_target keeps stock-lockstep peer waits
        # well below the fixed 1.5-frame target baseline (~15/match) while staying bit-identical.
        waits = []
        for seed in range(1, 9):
            code, out, solo = self.run_one(105, 45, 2, 8, 5, 2, 'solo', 0, seed=seed)
            self.assertEqual(code, 0, out)
            waits.append(solo[2])
        self.assertLess(sum(waits) / len(waits), 9.0, f'mean peer waits {sum(waits)/len(waits):.2f}: {waits}')

    def test_slow_catchup_keeps_sending_to_peer(self):
        # When rollback catch-ups take real wall-clock time (10 ms/frame), rb_solo_hle_step keeps 0x81 sends
        # and on-schedule live pad reads alive during rb_fast > 0 so peer waits stay well below the silent baseline (~146).
        waits = []
        for seed in range(1, 7):
            code, out, solo = self.run_one(105, 15, 2, 8, 4, 2, 'solo', 0, seed=seed, extra_env={'CATCH_FRAME_MS': '10.0'})
            self.assertEqual(code, 0, out)
            self.assertEqual(solo[1], 0, out)
            waits.append(solo[2])
        self.assertLess(sum(waits) / len(waits), 130.0, f'mean peer waits {sum(waits)/len(waits):.2f}: {waits}')

    def test_stall_load_does_not_silence_sends(self):
        # After a peer stall, kernel_rb_load() rewinds the fixed guest clock (rb_vtick) back to the pre-stall save.
        # Carrying host-side SO.sent136/144 across the load (mode='sent_clock', legacy guest step) puts the last-send
        # timestamp in the future of rb_vtick, trapping both games in a repeating burst/freeze death loop.
        code_bug, out_bug, bug = self.run_one(64, 5, 0, 6, 2, 2, 'sent_clock', extra_env={'STALL': '500:800', 'SSBU_RB_SOLO_HLE': '0'})
        self.assertIsNotNone(bug, out_bug)
        self.assertTrue(code_bug != 0 or bug[2] > 50, f'expected host-carried sent136/144 to freeze peer: {out_bug}')
        self.assertGreater(bug[1], 100, f'expected host-carried sent136/144 to cascade stalls: {out_bug}')
        for hle in ('1', '0'):
            with self.subTest(hle=hle):
                code_fix, out_fix, fix = self.run_one(64, 5, 0, 6, 2, 2, 'solo', extra_env={'STALL': '500:800', 'SSBU_RB_SOLO_HLE': hle})
                self.assertEqual(code_fix, 0, out_fix)
                self.assertEqual(fix[2], 0, f'expected clean sends (hle={hle}) to keep peer smooth: {out_fix}')
                self.assertLessEqual(fix[1], 55, out_fix)

    def test_the_test_can_fail(self):
        for bug in ('packets', 'pads', 'checks', 'end'):
            with self.subTest(bug=bug):
                # (bug='end' needs guesses at fight end; at 41 ms with improved pacing the end is already real;
                # bug='pads' tests the legacy guest pad-read hook with SSBU_RB_SOLO_HLE=0)
                line = (95, 8, 1, 8, 1, 2) if bug == 'end' else (41, 3, 1, 5, 2, 2)
                extra = {'SSBU_RB_SOLO_HLE': '0'} if bug == 'pads' else None
                code, out, _ = self.run_one(*line, bug, extra_env=extra)
                self.assertNotEqual(code, 0, out)


if __name__ == '__main__':
    unittest.main()
