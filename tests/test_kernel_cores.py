"""The kernel's three guest cores with guest threads that wait inside a native function (tools/dev/schedtest.c), with no game.

A plugin's hook that reads a file waits that way. Such a thread was once started again from an old place while its call still
waited, and HewDraw Remix crashed as it booted."""
import os
import platform
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'tools'))
import cc

if os.name == 'nt':
    HAVE_CLANG = os.path.exists(cc.CLANG) or shutil.which(cc.CLANG) is not None
else:
    HAVE_CLANG = shutil.which('clang') is not None and platform.machine() in (('arm64',) if sys.platform == 'darwin' else ('x86_64', 'AMD64'))


def build(folder):
    """(as test_kernel_map_memory.py builds maptest.c)"""
    src = str(ROOT / 'tools' / 'dev' / 'schedtest.c')
    if os.name == 'nt':
        exe = os.path.join(folder, 'schedtest.exe')
        cmd = [cc.CLANG, '/nologo', '/O1', *cc.LINK_FLAGS, *cc.BASE_CFLAGS, src, '/Fe' + exe, '/Fo' + os.path.join(folder, 'schedtest.obj'),
               '/link', *cc.LINK_OPTIONS, '/HIGHENTROPYVA:NO']
    else:
        exe = os.path.join(folder, 'schedtest')
        mac = sys.platform == 'darwin'
        layer = ['runtime/linux/win32.c', *(['runtime/macos/memory.c', 'runtime/macos/platform.c'] if mac else ['-lpthread', '-lm'])]
        cmd = ['clang', '-O1', '-w', '-I' if mac else '-idirafter', 'runtime/macos/include', '-I', 'runtime/linux/include', '-I', 'runtime',
               src, *layer, '-o', exe]
    r = subprocess.run(cmd, cwd=ROOT, capture_output=True, text=True)
    if r.returncode:
        raise AssertionError('schedtest.c did not build:\n' + r.stdout + r.stderr)
    return exe


@unittest.skipUnless(HAVE_CLANG, 'needs clang on x86-64 Linux or an Apple silicon Mac, or clang-cl on Windows')
class KernelCoresTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.dir = tempfile.mkdtemp(prefix='schedtest ')
        cls.exe = build(cls.dir)

    @classmethod
    def tearDownClass(cls):
        shutil.rmtree(cls.dir, ignore_errors=True)

    def schedtest(self, part):
        r = subprocess.run([self.exe, part], capture_output=True, text=True, timeout=90)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertRegex(r.stdout, r'(?m)^ok: \d+ threads ended')

    def test_a_waiting_call_goes_on_once_and_under_another(self):
        self.schedtest('order')

    def test_many_waits_with_holds_saves_and_loads(self):
        self.schedtest('stress')


if __name__ == '__main__':
    unittest.main()
