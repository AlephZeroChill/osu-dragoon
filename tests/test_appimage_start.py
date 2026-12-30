"""An OpenSmash AppImage's start (tools/linux/appimage_start.py): what it puts into the player's folder, what a newer
one replaces and removes there, and what stays the player's."""
import os
import pathlib
import sys
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / 'tools' / 'linux'))


@unittest.skipUnless(sys.platform.startswith('linux'), 'Linux only')
class Start(unittest.TestCase):
    def setUp(self):
        import appimage_start
        self.start = appimage_start
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.home = os.path.join(self.tmp.name, 'home', 'OpenSmash')

    def package(self, name, files):
        """A package with these files (a text, or a link's target in a list); a name that ends in .sh can be run."""
        folder = os.path.join(self.tmp.name, name)
        lines = []
        for path, text in {self.start.LOBBY_AS_IT_CAME: files.get(self.start.LOBBY, ''), **files}.items():
            full = os.path.join(folder, path)
            os.makedirs(os.path.dirname(full), exist_ok=True)
            if isinstance(text, list):
                os.symlink(text[0], full)
                lines.append(f'link:{text[0]} - {path}\n')
                continue
            pathlib.Path(full).write_text(text)
            os.chmod(full, 0o755 if path.endswith('.sh') else 0o644)
            lines.append(f'{hash(text):x} {os.stat(full).st_mode & 0o777:o} {path}\n')
        (pathlib.Path(folder) / self.start.FILES).write_text(''.join(lines))
        return folder

    def read(self, path):
        return pathlib.Path(self.home, path).read_text()

    def test_the_first_start_puts_everything_into_the_folder(self):
        one = self.package('one', {'tools/a file.py': 'a', 'play.sh': 'play', 'bin/python3': 'python', 'bin/python': ['python3']})
        self.assertEqual(self.start.install(one, self.home), 5)
        self.assertEqual((self.read('tools/a file.py'), self.read('bin/python')), ('a', 'python'))
        self.assertTrue(os.path.islink(os.path.join(self.home, 'bin/python')))
        self.assertTrue(os.access(os.path.join(self.home, 'play.sh'), os.X_OK))
        self.assertFalse(os.access(os.path.join(self.home, 'tools/a file.py'), os.X_OK))
        self.assertEqual(self.start.install(one, self.home), 0)

    def test_a_newer_one_replaces_its_own_files_only(self):
        self.start.install(self.package('one', {'a.py': 'a', 'b.py': 'b', 'gone.py': 'g', 'link': ['a.py']}), self.home)
        yours = {'save/system_data.bin': 'save', 'mods/skin/config.json': 'mod', 'config/settings.txt': 'mine'}
        for path, text in yours.items():
            os.makedirs(os.path.dirname(os.path.join(self.home, path)), exist_ok=True)
            pathlib.Path(self.home, path).write_text(text)
        two = self.package('two', {'a.py': 'a', 'b.py': 'b2', 'new.py': 'n', 'link': ['b.py']})
        self.assertEqual(self.start.install(two, self.home), 4)
        self.assertEqual([self.read(p) for p in ('a.py', 'b.py', 'new.py', 'link')], ['a', 'b2', 'n', 'b2'])
        self.assertFalse(os.path.exists(os.path.join(self.home, 'gone.py')))
        self.assertEqual({p: self.read(p) for p in yours}, yours)

    def test_one_that_was_stopped_is_done_again(self):
        one = self.package('one', {'a.py': 'a', 'b.py': 'b'})
        os.remove(os.path.join(one, 'b.py'))
        with self.assertRaises(OSError):
            self.start.install(one, self.home)
        pathlib.Path(one, 'b.py').write_text('b')
        self.assertEqual(self.start.install(one, self.home), 3)
        self.assertEqual(self.read('b.py'), 'b')

    def test_your_lobby_stays(self):
        self.start.install(self.package('one', {'online_server.txt': 'old.example\n'}), self.home)
        lobby = pathlib.Path(self.home, 'online_server.txt')
        lobby.write_text('old.example MYCODE\n')
        self.start.install(self.package('two', {'online_server.txt': 'new.example\n'}), self.home)
        self.assertEqual(lobby.read_text(), 'new.example MYCODE\n')
        lobby.write_text('mine.example\n')
        self.start.install(self.package('three', {'online_server.txt': 'newer.example\n'}), self.home)
        self.assertEqual(lobby.read_text(), 'mine.example\n')

    def test_a_folder_that_is_somebody_elses_is_left_alone(self):
        os.makedirs(self.home)
        pathlib.Path(self.home, 'thesis.txt').write_text('years')
        with self.assertRaises(SystemExit):
            self.start.install(self.package('one', {'a.py': 'a'}), self.home)
        self.assertEqual(os.listdir(self.home), ['thesis.txt'])

    def test_a_launcher_was_used_before(self):
        """The launcher keeps the fighters' pictures and more there, wherever OpenSmash itself is."""
        for name in 'fighter-icons', 'licenses', 'menu-sounds', 'beta':
            os.makedirs(os.path.join(self.home, name))
        pathlib.Path(self.home, 'fighter-icons', 'mario.png').write_text('picture')
        pathlib.Path(self.home, 'project_folder.txt').write_text('/games/smash')
        self.start.install(self.package('one', {'a.py': 'a'}), self.home)
        self.assertEqual((self.read('a.py'), self.read('fighter-icons/mario.png')), ('a', 'picture'))

    def test_where_it_goes(self):
        self.assertEqual(self.start.home({'HOME': '/h'}), '/h/.local/share/OpenSmash')
        self.assertEqual(self.start.home({'HOME': '/h', 'XDG_DATA_HOME': '/d'}), '/d/OpenSmash')
        self.assertEqual(self.start.home({'HOME': '/h', 'XDG_DATA_HOME': '/d', 'OPENSMASH_HOME': '/games/smash'}), '/games/smash')

    def test_update_only_installs_without_launching(self):
        from unittest import mock
        one = self.package('one', {'tools/a.py': 'v2'})
        with mock.patch.object(self.start, 'PACKAGE', one), \
                mock.patch.dict(os.environ, {'OPENSMASH_HOME': self.home}), \
                mock.patch.object(os, 'execvp', side_effect=AssertionError('must not launch')):
            self.assertEqual(self.start.main(['--update-only']), 0)
        self.assertEqual(self.read('tools/a.py'), 'v2')

    def test_plugins_of_another_version_are_prepared_again(self):
        """...and only those: the game's own program needs nothing (an older version's list names it too)."""
        from unittest import mock
        for listed, stale, expected in (None, True, 0), ('main\nsdk\nlibhook\n', False, 1), ('libhook\n', True, 2):
            with self.subTest(listed=listed, stale=stale), tempfile.TemporaryDirectory() as folder:
                modules = pathlib.Path(folder, 'dump', 'modules')
                modules.mkdir(parents=True)
                if listed:
                    (modules / 'modules.txt').write_text(listed)
                ran = []
                def run(command, cwd=None, check=False):
                    ran.append(command)
                    return mock.Mock(returncode=int(stale))
                with mock.patch.object(self.start.subprocess, 'run', run):
                    self.start.refresh_plugins(folder)
                self.assertEqual(len(ran), expected)
                self.assertEqual(any('dragoon.py' in part for command in ran for part in command), expected == 2)

    def test_older_appimage_does_not_downgrade_newer_install(self):
        newer = self.package('newer', {
            'build-linux/shipped.txt': 'runtime 0x1\ntag v0.6.4-dragoon.3\n',
            'tools/a.py': 'v3',
        })
        older = self.package('older', {
            'build-linux/shipped.txt': 'runtime 0x1\ntag v0.6.4-dragoon.1\n',
            'tools/a.py': 'v1',
        })
        self.assertGreater(self.start.install(newer, self.home), 0)
        self.assertEqual(self.start.install(older, self.home), 0)
        self.assertEqual(self.read('tools/a.py'), 'v3')
        self.assertIn('v0.6.4-dragoon.3', self.read('build-linux/shipped.txt'))

    def test_update_only_error_does_not_open_gui_dialog(self):
        from unittest import mock
        os.makedirs(self.home)
        pathlib.Path(self.home, 'thesis.txt').write_text('not an appimage folder')
        one = self.package('one', {'tools/a.py': 'v2'})
        with mock.patch.object(self.start, 'PACKAGE', one), \
                mock.patch.dict(os.environ, {'OPENSMASH_HOME': self.home}), \
                mock.patch.object(self.start, 'show', side_effect=AssertionError('must not block on GUI dialog')):
            self.assertEqual(self.start.main(['--update-only']), 1)


if __name__ == '__main__':
    unittest.main()
