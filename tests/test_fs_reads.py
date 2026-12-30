"""The game's reads during rollback (runtime/hle_fs_reads.h) through tools/dev/fstest.c and fstest_reads.h, on a made-up game:
threads that read files whose every byte is known, stopped at any moment, and put back in the middle of a read as a savestate's
load does. Needs clang on x86-64 Linux; the runs go side by side."""
from pathlib import Path
import os
import platform
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / 'tests'))
HERE = sys.platform == 'linux' and platform.machine() == 'x86_64' and shutil.which('clang') is not None
RUNS = {
    'fast': ({}, 'stress', '4'),
    'slow': ({'SSBU_RB_TEST_SLOW_READS': '3'}, 'stress', '4'),
    'pause': ({'SSBU_RB_TEST_SLOW_READS': '200'}, 'stress', '3'),
    'pause, as before': ({'SSBU_RB_TEST_SLOW_READS': '200', 'SSBU_RB_READS': '0'}, 'stress', '3'),
    'ahead': ({}, 'bit-by-bit'),
    'not ahead': ({'SSBU_RB_READ_AHEAD': '0'}, 'bit-by-bit'),
}


@unittest.skipUnless(HERE, 'needs clang on x86-64 Linux')
class ReadTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        import test_fs_journal
        (ROOT / 'build').mkdir(exist_ok=True)
        cls.dir = tempfile.mkdtemp(prefix='fsreads-', dir=ROOT / 'build')   # (not in /tmp, which may be memory: nothing comes from the disk there)
        exe = test_fs_journal.build(cls.dir)
        clean = {k: v for k, v in os.environ.items() if not k.startswith('SSBU_')}
        started = {}
        for name, (env, *args) in RUNS.items():
            folder = tempfile.mkdtemp(dir=cls.dir)
            started[name] = subprocess.Popen([exe, folder, 'reads', *args], env={**clean, **env}, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        cls.found = {}
        for name, p in started.items():
            try:
                out, err = p.communicate(timeout=60)
            except subprocess.TimeoutExpired:   # (a thread that never got its bytes, or never stopped)
                p.kill()
                out, err = p.communicate()
                out += 'FAIL: it hung\n'
            numbers = {k: float(v) for k, v in (line.split() for line in out.splitlines() if len(line.split()) == 2)}
            cls.found[name] = (p.returncode, out + err[-2000:], numbers)

    @classmethod
    def tearDownClass(cls):
        shutil.rmtree(cls.dir, ignore_errors=True)

    def run_of(self, name):
        code, text, numbers = self.found[name]
        self.assertEqual(code, 0, text)
        self.assertNotIn('FAIL', text)
        self.assertGreater(numbers['reads'], 20, text)
        self.assertEqual(numbers['wrong'], 0, text)
        return numbers

    def test_every_byte_is_right(self):
        """Whatever is saved and loaded in between, a read returns what is in the file."""
        for name in ('fast', 'slow'):
            n = self.run_of(name)
            self.assertGreater(n['loads'], 20)
        self.assertGreater(n['loads_in_read'], 100)

    def test_a_slow_disk_holds_nothing_up(self):
        """Each read takes 200 ms: a save doesn't wait for them, and before, it did."""
        self.assertLess(self.run_of('pause')['longest_hold'], 60)
        self.assertGreater(self.run_of('pause, as before')['longest_hold'], 100)

    def test_reading_ahead(self):
        """A file read bit by bit is in memory before it is wanted, but for the first reads."""
        without = self.run_of('not ahead')
        self.assertEqual(without['ahead'], 0)
        with_it = self.run_of('ahead')
        self.assertGreater(with_it['ahead'], 90)
        self.assertEqual(with_it['kept'], 0)   # (nothing of a closed file stays)
        if without['disk'] < without['reads'] / 2:
            self.skipTest('this file system keeps the file in memory, or cannot say what is')
        self.assertLess(with_it['disk'], with_it['reads'] / 10)


if __name__ == '__main__':
    unittest.main()
