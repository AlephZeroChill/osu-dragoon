"""A picture's commands given in the pass that recorded them (runtime/same_pass.h, runtime/hle_latency.c "SSBU_SAME_PASS";
docs/TESTING-RUNS.md): which command set is given and when on a toy game through tools/dev/sptest.c, with no game - every
picture into the buffer it was recorded for, never an older one over a newer, a buffer without commands said to have none,
one pass sooner with it, and its rests. Then what ties it into the runtime, read from the sources."""
from pathlib import Path
import os
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / 'tools'))
import cc  # noqa: E402

if os.name == 'nt':
    HAVE_CLANG = os.path.exists(cc.CLANG) or shutil.which(cc.CLANG) is not None
else:
    HAVE_CLANG = shutil.which('clang') is not None


def src(name):
    return (ROOT / 'runtime' / name).read_text(encoding='utf-8')


@unittest.skipUnless(HAVE_CLANG, 'needs clang-cl on Windows (deps\\llvm, or Visual Studio\'s C++ Clang tools), or clang')
class ToyGame(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.dir = tempfile.mkdtemp(prefix='sptest ')
        cls.addClassCleanup(shutil.rmtree, cls.dir, ignore_errors=True)
        source = str(ROOT / 'tools' / 'dev' / 'sptest.c')
        if os.name == 'nt':
            cls.exe = os.path.join(cls.dir, 'sptest.exe')
            cmd = [cc.CLANG, '/nologo', '/O2', '/W3', '/WX', source, '/Fe' + cls.exe, '/Fo' + cls.dir + os.sep]
        else:
            cls.exe = os.path.join(cls.dir, 'sptest')
            cmd = ['clang', '-O2', '-Wall', '-Werror', source, '-o', cls.exe]
        r = subprocess.run(cmd, cwd=ROOT, capture_output=True, text=True)
        if r.returncode:
            raise AssertionError('sptest did not build:\n' + r.stdout + r.stderr)

    def test_sets(self):
        r = subprocess.run([self.exe], capture_output=True, text=True, timeout=60)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertRegex(r.stdout, r'(^|\n)\d+ checks, 0 failed\n$')
        self.assertIn('delay: a picture is given 2 passes after its own, with the switch 1\n', r.stdout)


class Wiring(unittest.TestCase):
    def test_switch(self):
        latency = src('hle_latency.c')
        self.assertIn('getenv("SSBU_SAME_PASS")', latency)
        self.assertIn('return v + same.now;', latency, 'the window buffer and the command set change together')
        self.assertIn('v = LATE_WHOLE && !(e && *e == \'0\') && frame_index_shift() == 1 && vi_ready_wanted();', latency,
                      'only with Dragoon, from the frame index it was made for, and with pictures shown once drawn')
        self.assertIn('game_fight_on() && rt_refresh_mult <= 1 && !same_pass_rests(', latency,
                      'only in a fight, not with frame_rate above 60, and resting if late')
        docs = (ROOT / 'docs' / 'TESTING-RUNS.md').read_text(encoding='utf-8')
        self.assertIn('| `SSBU_SAME_PASS=0` |', docs)

    def test_modules_translated_the_same(self):
        """The functions that are native only for the pictures, so that turning them off needs no other modules."""
        modules = src('dragoon_modules.c')
        for name in ('7103864cb0', '7103619630', '7103785da0', 'SSBU_SAME_PASS'):
            self.assertIn(name, modules)

    def test_safe_point(self):
        wraps = src('hle_rb_wraps.c')
        self.assertIn('draw_late_safe_point()', wraps)
        self.assertIn('same_pass_safe_point()', wraps)

    def test_display(self):
        vi = src('ipc_vi.c')
        self.assertIn('void vi_picture_given(int drawn)', vi)
        self.assertIn('same_pass_now()', vi, 'a picture is shown only once it is drawn')


if __name__ == '__main__':
    unittest.main()
