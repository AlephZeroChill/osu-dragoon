"""An update inside a package that holds the game too: update.py's choice of the update's program,
and the build passing that choice on. Made-up NCAs; no game files."""
from pathlib import Path
import os
import runpy
import sys
import tempfile
import types
import unittest
from unittest import mock

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / 'tools'))
import update  # noqa: E402

PROGRAM, CONTROL = 0, 2
CTR, BKTR = 3, 4   # a section's encryption: a whole RomFS, or an update's patch over the base


def nca(content_type, romfs_enc=None):
    section = types.SimpleNamespace(enc_type=romfs_enc) if romfs_enc is not None else None
    return types.SimpleNamespace(content_type=content_type, section=lambda index, s=section: s if index == 0 else None)


class PickPatchProgramTests(unittest.TestCase):
    def test_update_package(self):
        prog = nca(PROGRAM, BKTR)
        self.assertIs(update.pick_patch_program([('a.nca', prog), ('b.nca', nca(CONTROL, CTR))]), prog)

    def test_game_and_update_in_one_package(self):
        base, patch = nca(PROGRAM, CTR), nca(PROGRAM, BKTR)
        ncas = [('base.nca', base), ('control.nca', nca(CONTROL, CTR)), ('update.nca', patch)]
        self.assertIs(update.pick_patch_program(ncas), patch)                            # the one with a patch RomFS
        self.assertIs(update.pick_patch_program(ncas, inner='UPDATE.nca'), patch)        # or by name
        with self.assertRaises(SystemExit):
            update.pick_patch_program(ncas, inner='missing.nca')

    def test_no_choice(self):
        with self.assertRaises(SystemExit):
            update.pick_patch_program([('c.nca', nca(CONTROL, CTR))])
        with self.assertRaises(SystemExit):
            update.pick_patch_program([('a.nca', nca(PROGRAM, BKTR)), ('b.nca', nca(PROGRAM, BKTR))])
        lone = nca(PROGRAM, CTR)   # (a lone program is taken as given: Patch then says it is no patch)
        self.assertIs(update.pick_patch_program([('a.nca', lone)]), lone)


class BuildPassesTheChoiceTests(unittest.TestCase):
    """build_game's data step on a package holding the game and its update: the base is decrypted
    out of it, and update.py is told which program in it is the update's."""

    def setUp(self):
        self.temp = tempfile.TemporaryDirectory(prefix='update-package-test-')
        self.addCleanup(self.temp.cleanup)
        top = Path(self.temp.name)
        self.game, self.modules = top / 'game', top / 'port' / 'dump' / 'modules'
        self.game.mkdir()
        self.modules.mkdir(parents=True)
        self.calls = []
        build = runpy.run_path(str(ROOT / 'tools/build_game.py'), run_name='build_game_package')['write_romfs_cfg']
        self.g = build.__globals__   # (the module's own globals: run_path returns a copy)
        self.g.update(ROOT=str(top / 'port'), MODULES=str(self.modules), log=lambda msg='': None,   # (as test_build_game.py)
                      run=lambda args, failure: self.calls.append([str(a) for a in args]))
        self.write_romfs_cfg = build

    def record(self, name, kind, romfs, container):
        path = self.game / (container or name)
        return {'path': str(path), 'name': name, 'container': container, 'type': 'program', 'kind': kind,
                'romfs': romfs, 'app': '01006A800016E000', 'title_id': '01006A800016E000', 'size': 10, 'version': None}

    def apply_call(self, program, base):
        result = {'contents': [base, program]}
        self.write_romfs_cfg(str(self.game), 'keys', lambda: (program['path'], 0x01006A800016E000, program, result))
        return next(c for c in self.calls if 'update.py' in ' '.join(c))

    def test_one_package(self):
        program = self.record('update.nca', 'update', 'patch', 'game+update.nsp')
        base = self.record('base.nca', 'base', 'encrypted', 'game+update.nsp')
        call = self.apply_call(program, base)
        self.assertEqual(call[call.index('apply') + 1], str(self.game / 'game+update.nsp'))
        self.assertEqual(call[call.index('--inner') + 1], 'update.nca')
        self.assertIn('--no-exefs', call)
        self.assertNotIn('--no-verify-exact', call)
        decrypt = next(c for c in self.calls if 'decrypt' in c)
        self.assertEqual(decrypt[decrypt.index('--inner') + 1], 'base.nca')     # the base out of the same package

    def test_an_update_over_the_original_release_is_sampled_with_dragoon(self):
        """SSBU_VERIFY_UPDATE=0, which build_game.py sets for a build with Dragoon."""
        env = {}
        self.g['dragoon_defaults'](env)
        with mock.patch.dict(os.environ, SSBU_VERIFY_UPDATE=env['SSBU_VERIFY_UPDATE']):
            call = self.apply_call(self.record('update.nca', 'update', 'patch', None), self.record('base.nca', 'base', 'plain', None))
        self.assertIn('--no-verify-exact', call)

    def test_loose_update_nca(self):
        program = self.record('update.nca', 'update', 'patch', None)
        base = self.record('base.nca', 'base', 'plain', None)
        call = self.apply_call(program, base)
        self.assertNotIn('--inner', call)

    def test_unconfirmed_blocks_warn(self):
        """update.py leaving blocks unconfirmed (a base with an earlier update merged in, what most
        players have): the build goes on and says so in a WARNING line, with the count."""
        logged = []
        self.g['log'] = logged.append

        def run(args, failure):
            self.calls.append([str(a) for a in args])
            if 'update.py' in ' '.join(map(str, args)):
                (self.modules / 'romfs.unverified.txt').write_text(
                    '# 16 KB blocks ...\n# 3 blocks, 2 inside files the game loads\n'
                    '613780 0x257650000\n  loaded file data.arc+0x100\n613781 0x257654000\n  loaded file data.arc+0x100\n'
                    '9 0x24000\n  listed no file: padding between files\n')
        self.g['run'] = run
        program = self.record('update.nca', 'update', 'patch', None)
        base = self.record('base.nca', 'base', 'plain', None)
        self.apply_call(program, base)
        warning = [line for line in logged if 'WARNING' in line]
        self.assertEqual(len(warning), 1)
        self.assertIn('WARNING: 3 blocks of 16 KB of the game\'s data (2 of them inside files the game loads)', warning[0])
        self.assertIn('romfs.unverified.txt', warning[0])
        self.assertIn('the crash may come from these blocks', warning[0])

    def test_no_report_no_warning(self):
        logged = []
        self.g['log'] = logged.append
        self.apply_call(self.record('update.nca', 'update', 'patch', None), self.record('base.nca', 'base', 'plain', None))
        self.assertFalse([line for line in logged if 'WARNING' in line])

    def test_a_build_with_dragoon_reads_in_place(self):
        """Neither the game nor its update is copied, unless a variable says so."""
        env = {}
        self.g['dragoon_defaults'](env)
        self.assertEqual((env['SSBU_DATA_IN_PLACE'], env['SSBU_UPDATE_IN_PLACE']), ('1', 'new'))
        env = {'SSBU_DATA_IN_PLACE': '0'}
        self.g['dragoon_defaults'](env)
        self.assertEqual((env['SSBU_DATA_IN_PLACE'], env.get('SSBU_UPDATE_IN_PLACE')), ('0', None))
        env = {'SSBU_UPDATE_IN_PLACE': '0', 'SSBU_VERIFY_UPDATE': '1'}
        self.g['dragoon_defaults'](env)
        self.assertEqual((env['SSBU_UPDATE_IN_PLACE'], env['SSBU_VERIFY_UPDATE']), ('0', '1'))


class InPlacePatchTests(unittest.TestCase):
    """In-place BKTR patch reading via romfs.crypt + CryptFile binary search: no romfs_patch.bin written,
    and base + update NCAs inside one .nsp coexist in romfs.crypt."""

    def test_crypt_file_coexisting_ncas_and_many_regions(self):
        import nca
        AES = nca.AES

        with tempfile.TemporaryDirectory(prefix='in-place-crypt-') as tmp:
            top = Path(tmp)
            cfg = str(top / 'romfs.cfg')
            blob = top / 'combo.nsp'
            key_base, ctr_base = bytes(range(16)), bytes(range(8))
            key_upd, ctr_upd = bytes(range(16, 32)), bytes(range(8, 16))
            base_nca_off, upd_nca_off = 0x1000, 0x10000
            raw = bytearray(0x40000)

            def encrypt_into(nca_off, start, end, key, ctr_hi, plain):
                assert len(plain) == end - start
                rel = start - nca_off
                iv = ctr_hi + (rel >> 4).to_bytes(8, 'big')
                raw[start:end] = AES.new(key, AES.MODE_CTR, nonce=b'', initial_value=int.from_bytes(iv, 'big')).encrypt(plain)

            base_plain = bytes((i * 13 + 7) & 0xFF for i in range(0x2000))
            encrypt_into(base_nca_off, base_nca_off + 0x200, base_nca_off + 0x2200, key_base, ctr_base, base_plain)
            upd_regions = []
            upd_plains = []
            for k in range(30):
                s = upd_nca_off + 0x400 + k * 0x1000
                e = s + 0x1000
                ctr_k = ctr_upd[:4] + (k + 1).to_bytes(4, 'big')
                pt = bytes(((i + k * 29) & 0xFF) for i in range(0x1000))
                encrypt_into(upd_nca_off, s, e, key_upd, ctr_k, pt)
                upd_regions.append((s, e, upd_nca_off, key_upd, ctr_k))
                upd_plains.append((s, pt))
            blob.write_bytes(raw)

            nca.add_crypt(cfg, str(blob), base_nca_off + 0x200, base_nca_off + 0x2200, base_nca_off, key_base, ctr_base)
            nca.add_crypts(cfg, str(blob), upd_nca_off, len(raw), upd_regions)
            crypt = nca.read_crypt(cfg)
            self.assertEqual(len(crypt[nca._same(str(blob))]), 31)   # base + 30 update BKTR regions coexist

            with nca.open_source(str(blob), crypt) as f:
                f.seek(base_nca_off + 0x200 + 19)
                self.assertEqual(f.read(500), base_plain[19:519])
                # Read spanning two update BKTR regions with different counters
                s0, pt0 = upd_plains[14]
                s1, pt1 = upd_plains[15]
                f.seek(s0 + 0xF00)
                self.assertEqual(f.read(0x200), pt0[0xF00:] + pt1[:0x100])
                # Last region
                sl, ptl = upd_plains[-1]
                f.seek(sl + 3)
                self.assertEqual(f.read(128), ptl[3:131])


if __name__ == '__main__':
    unittest.main()
