"""The Vulkan back end's glslang path (docs/TECHNICAL.md, "A second back end: Vulkan"): ssbu_glslang.dll
made by tools/glslang_lib.py, and tools/dev/glslangtest.c running a sample of Prepare Shaders' pack
(dump/aot/programs.pack) through it. Windows with deps/glslang only; the pack part needs a game folder."""
import os
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / 'tools'))

if os.name == 'nt':
    import cc  # noqa: E402
    import glslang_lib  # noqa: E402
    HAVE = glslang_lib.have() and os.path.exists(cc.CLANG)
else:
    HAVE = False
PACK = ROOT / 'dump' / 'aot' / 'programs.pack'


@unittest.skipUnless(HAVE, "Windows with deps/glslang (tools/glslang_lib.py) only")
class GlslangTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.folder = tempfile.mkdtemp(prefix='glslangtest ')
        cls.dll = os.path.join(cls.folder, glslang_lib.DLL_NAME)
        if not glslang_lib.build(cls.dll, log=lambda *_: None):
            raise AssertionError('ssbu_glslang.dll did not build')
        cls.exe = os.path.join(cls.folder, 'glslangtest.exe')
        r = subprocess.run([cc.CLANG, '/nologo', '/O1', *cc.LINK_FLAGS, *cc.CFLAGS, 'tools/dev/glslangtest.c', 'runtime/gpu_shader.c',
                            '/Fe' + cls.exe, '/Fo' + cls.folder + os.sep, '/link', *cc.LINK_OPTIONS, 'd3dcompiler.lib'],
                           cwd=ROOT, capture_output=True, text=True)
        if r.returncode:
            raise AssertionError('glslangtest.c did not build:\n' + r.stdout + r.stderr)

    def test_dll_exports(self):
        import ctypes
        lib = ctypes.WinDLL(self.dll)
        self.assertTrue(hasattr(lib, 'ssbu_hlsl_to_spirv'))
        self.assertTrue(hasattr(lib, 'ssbu_spirv_free'))
        # (the SPIR-V cache files' names carry it: the shim's revision in the top byte, then glslang's version)
        lib.ssbu_glslang_version.restype = ctypes.c_uint32
        version = lib.ssbu_glslang_version()
        self.assertGreaterEqual(version >> 24, 1)
        self.assertNotEqual(version & 0xFFFFFF, 0)

    def test_stl_fallback(self):
        # Older Visual Studio toolsets lack these; glslang 16.6.0 calls the byte version.
        exe = os.path.join(self.folder, 'stlfallback.exe')
        main = os.path.join(self.folder, 'stlfallback_main.c')
        Path(main).write_text('''#include <stddef.h>
#include <stdint.h>
size_t __stdcall __std_find_first_of_trivial_pos_1(const void *, size_t, const void *, size_t);
size_t __stdcall __std_find_first_of_trivial_pos_4(const void *, size_t, const void *, size_t);
int main(void) {
    const uint32_t wide[] = {7, 8, 9};
    return !(__std_find_first_of_trivial_pos_1("hello world", 11, " w", 2) == 5 &&
             __std_find_first_of_trivial_pos_1("hello", 5, "xyz", 3) == SIZE_MAX &&
             __std_find_first_of_trivial_pos_1("", 0, "a", 1) == SIZE_MAX &&
             __std_find_first_of_trivial_pos_4(wide, 3, wide + 2, 1) == 2);
}
''')
        r = subprocess.run([cc.CLANG, '/nologo', *cc.LINK_FLAGS, main, glslang_lib.STL_FALLBACK, '/Fe' + exe,
                            '/Fo' + self.folder + os.sep, '/link', *cc.LINK_OPTIONS], capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertEqual(subprocess.run([exe]).returncode, 0)

    @unittest.skipUnless(PACK.exists(), 'no dump/aot/programs.pack (tools/shader_aot.py --dry makes it)')
    def test_pack_sample(self):
        r = subprocess.run([self.exe, str(PACK), '-every', '500'], capture_output=True, text=True, timeout=1200)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr[-3000:])
        self.assertIn('0 failed', r.stdout)


if __name__ == '__main__':
    unittest.main()


@unittest.skipUnless(os.name == 'nt', 'Windows compiler driver only')
class OlderToolsetFallback(unittest.TestCase):
    def test_missing_stl_symbol_retries_with_fallback(self):
        from unittest.mock import patch
        with tempfile.TemporaryDirectory() as temporary:
            dll = str(Path(temporary) / 'translator.dll')
            commands = []

            def link(command, **kwargs):
                commands.append(command[:])
                if len(commands) == 1:
                    return subprocess.CompletedProcess(command, 1, '', '__std_find_first_of_trivial_pos_1')
                output = next(arg[3:] for arg in command if arg.startswith('/Fe'))
                Path(output).write_bytes(b'new translator')
                return subprocess.CompletedProcess(command, 0, '', '')

            with patch.object(glslang_lib, 'have', return_value=True), patch.object(glslang_lib, 'dll_current', return_value=False), patch.object(glslang_lib.subprocess, 'run', side_effect=link):
                self.assertTrue(glslang_lib.build(dll, log=lambda _: None))
            self.assertNotIn(glslang_lib.STL_FALLBACK, commands[0])
            self.assertIn(glslang_lib.STL_FALLBACK, commands[1])
            self.assertEqual(Path(dll).read_bytes(), b'new translator')

    def test_crt_repair_still_runs_before_stl_fallback(self):
        from types import SimpleNamespace
        from unittest.mock import Mock, patch
        with tempfile.TemporaryDirectory() as temporary:
            dll = str(Path(temporary) / 'translator.dll')
            commands = []
            repair = Mock(return_value=True)

            def link(command, **kwargs):
                commands.append(command[:])
                if len(commands) < 3:
                    message = glslang_lib.DLL_CRT[0] if len(commands) == 1 else '__std_find_first_of_trivial_pos_1'
                    return subprocess.CompletedProcess(command, 1, '', message)
                Path(next(arg[3:] for arg in command if arg.startswith('/Fe'))).write_bytes(b'new translator')
                return subprocess.CompletedProcess(command, 0, '', '')

            with patch.object(glslang_lib, 'have', return_value=True), patch.object(glslang_lib, 'dll_current', return_value=False), patch.object(glslang_lib.subprocess, 'run', side_effect=link), patch.dict(sys.modules, {'msvc_deps': SimpleNamespace(repair_crt_libs=repair)}):
                self.assertTrue(glslang_lib.build(dll, log=lambda _: None))
            repair.assert_called_once()
            self.assertNotIn(glslang_lib.STL_FALLBACK, commands[1])
            self.assertIn(glslang_lib.STL_FALLBACK, commands[2])

    def test_failed_fallback_keeps_existing_translator(self):
        from unittest.mock import patch
        with tempfile.TemporaryDirectory() as temporary:
            dll = Path(temporary) / 'translator.dll'
            dll.write_bytes(b'existing translator')
            failure = subprocess.CompletedProcess([], 1, '', '__std_find_first_of_trivial_pos_1')
            with patch.object(glslang_lib, 'have', return_value=True), patch.object(glslang_lib, 'dll_current', return_value=False), patch.object(glslang_lib.subprocess, 'run', return_value=failure):
                self.assertFalse(glslang_lib.build(str(dll), log=lambda _: None))
            self.assertEqual(dll.read_bytes(), b'existing translator')


@unittest.skipUnless(sys.platform.startswith('linux'), 'Linux native Vulkan glslang tests')
class LinuxVulkanGlslangTests(unittest.TestCase):
    def test_glslang_so_compiles_hlsl_to_spirv(self):
        import ctypes
        import glslang_lib
        if not glslang_lib.have():
            self.skipTest('deps/glslang is not unpacked')
        with tempfile.TemporaryDirectory(prefix='glslang_linux_') as d:
            so = os.path.join(d, glslang_lib.SO_NAME)
            self.assertTrue(glslang_lib.build(so, log=lambda *_: None))
            lib = ctypes.CDLL(so)
            lib.ssbu_glslang_version.restype = ctypes.c_uint32
            ver = lib.ssbu_glslang_version()
            self.assertGreaterEqual(ver >> 24, 1)
            self.assertNotEqual(ver & 0xFFFFFF, 0)
            lib.ssbu_hlsl_to_spirv.argtypes = [
                ctypes.c_int, ctypes.c_char_p,
                ctypes.POINTER(ctypes.POINTER(ctypes.c_uint32)),
                ctypes.POINTER(ctypes.c_size_t),
                ctypes.c_char_p, ctypes.c_size_t,
            ]
            lib.ssbu_hlsl_to_spirv.restype = ctypes.c_int
            lib.ssbu_spirv_free.argtypes = [ctypes.POINTER(ctypes.c_uint32)]
            for stage, hlsl in (
                (0, b'float4 main(float4 p : POSITION) : SV_Position { return p; }\n'),
                (1, b'float4 main() : SV_Target0 { return float4(1, 0, 0, 1); }\n'),
            ):
                words = ctypes.POINTER(ctypes.c_uint32)()
                count = ctypes.c_size_t(0)
                log = ctypes.create_string_buffer(1024)
                ok = lib.ssbu_hlsl_to_spirv(stage, hlsl, ctypes.byref(words), ctypes.byref(count), log, 1024)
                try:
                    self.assertEqual(ok, 1, log.value.decode('utf-8', 'replace'))
                    self.assertGreater(count.value, 16)
                    self.assertEqual(words[0], 0x07230203)
                finally:
                    if words:
                        lib.ssbu_spirv_free(words)

    def test_shaderaot_spirv_version_and_expected(self):
        import glslang_lib
        import shader_aot
        if not glslang_lib.have():
            self.skipTest('deps/glslang is not unpacked')
        with tempfile.TemporaryDirectory(prefix='shaderaot_vk_') as d:
            exe = os.path.join(d, 'shaderaot')
            shader_aot.build_tool(exe)
            name = shader_aot.spirv_names(exe, log=lambda *_: None)
            self.assertIsNotNone(name)
            self.assertRegex(name, r'^g\d+\.[0-9a-f]{8}$')
            expected = shader_aot.spirv_expected(str(ROOT))
            if expected:
                self.assertRegex(expected, r'^g\d+\.[0-9a-f]{8}$')

    def test_renderer_header_linux_defaults_to_auto(self):
        import shutil
        cc = shutil.which('clang') or shutil.which('cc')
        if not cc:
            self.skipTest('no C compiler')
        with tempfile.TemporaryDirectory(prefix='renderer_h_') as d:
            src = os.path.join(d, 'check.c')
            exe = os.path.join(d, 'check')
            Path(src).write_text(f'''#include <stdio.h>
#include <string.h>
#include "{ROOT / 'runtime' / 'renderer.h'}"
int main(void) {{
    if (strcmp(RENDERER_DEFAULT_NAME, "auto") != 0) return 1;
    if (renderer_parse("auto") != RENDERER_DEFAULT) return 2;
    if (renderer_parse("dxvk") != RENDERER_DEFAULT) return 3;
    if (renderer_parse("direct3d11") != RENDERER_D3D11) return 4;
    if (renderer_parse("dx11") != RENDERER_D3D11) return 5;
    if (renderer_parse("vulkan") != RENDERER_VULKAN) return 6;
    if (renderer_parse("vk") != RENDERER_VULKAN) return 7;
    if (renderer_parse("opengl") != -1) return 8;
    return 0;
}}
''')
            r = subprocess.run([cc, src, '-o', exe], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr)
            r = subprocess.run([exe], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, f'exit {r.returncode}')

    def test_game_waits_unpauses_linux_shader_aot(self):
        import fcntl
        from types import SimpleNamespace
        from unittest.mock import patch
        import shader_aot
        with tempfile.TemporaryDirectory(prefix='aot_locks_') as d:
            game_fd = os.open(os.path.join(d, shader_aot.GAME_LOCK), os.O_RDWR | os.O_CREAT, 0o644)
            waits_fd = os.open(os.path.join(d, shader_aot.GAME_WAITS), os.O_RDWR | os.O_CREAT, 0o644)
            try:
                fcntl.flock(game_fd, fcntl.LOCK_SH | fcntl.LOCK_NB)
                with patch.object(shader_aot, 'PREP', SimpleNamespace(cache=d)):
                    # Game running without waiting -> shader_aot pauses
                    self.assertTrue(shader_aot.game_running(d))
                    # Game holds game_waits.lock -> shader_aot must NOT pause (prevents deadlock)
                    fcntl.flock(waits_fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
                    self.assertFalse(shader_aot.game_running(d))
            finally:
                os.close(waits_fd)
                os.close(game_fd)
