"""bread-menuext file-manager integration: host logic and preload tests."""
import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
SOURCE = ROOT / 'menuext/source'
FILEMANAGER_PINS = {
    '03afe62d19eda785807ae716c45e43629a93c327c816713fc826c073d33554f4',
    '2e1ac52c67d789e5f789af281dc1b4da0b18edcd12386856df1c68fb033148f1',
    '654f7090728f71162d962fe68bcaaee24b200239dbd2738fb0f23d2e6351e189',
}
GXX = shutil.which('g++')


def compile_cxx(*arguments):
    subprocess.run([GXX, '-std=c++17', '-O1', '-Wall', '-Wextra', '-Werror', *map(str, arguments)],
                   check=True, stdout=subprocess.PIPE, stderr=subprocess.PIPE)


@unittest.skipUnless(GXX, 'host g++ required')
class FileTypeLogic(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.work = tempfile.TemporaryDirectory(prefix='menuext-logic-')
        cls.binary = Path(cls.work.name) / 'menuext-logic'
        compile_cxx('-I', SOURCE, ROOT / 'tests/menuext-logic.cpp', SOURCE / 'menuext.cpp',
                    '-ldl', '-lpthread', '-o', cls.binary)

    @classmethod
    def tearDownClass(cls):
        cls.work.cleanup()

    def group(self, name):
        result = subprocess.run([str(self.binary), name], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        self.assertEqual(result.returncode, 0, result.stdout)

    def test_extension_parsing(self):
        self.group('extensions')

    def test_mode_parsing(self):
        self.group('mode')

    def test_claim_resolution(self):
        self.group('claims')

    def test_list_injection(self):
        self.group('inject')

    def test_launch_decision(self):
        self.group('launch')

    def test_pin_separation(self):
        self.group('pins')

    def test_registry_parsing(self):
        self.group('registry')

    def test_check_mode(self):
        cases = {
            'id=2100\napp_id=com.example.app\nname=a\nexec=/a\nmenu=A\nservice=a\n': 'ok',
            'app_id=com.example.app\nname=a\nexec=/a\nmenu=A\nservice=a\n': 'ok',
            'id=2100\napp_id=org.bread.app.2100\nname=a\nexec=/a\nmenu=A\nservice=a\n': 'ok',
            'id=2100\napp_id=com.humanware.a\nname=a\nexec=/a\nmenu=A\nservice=a\n': 'reject: bad app_id',
            'id=2100\napp_id=com.example.app\nname=a\nexec=/a\nmenu=A\n': 'reject: menu without service',
            'id=2100\napp_id=org.example.a\nname=a\nexec=/a\nservice=a\n': 'ok',
            'id=2100\napp_id=a b\nname=a\nexec=/a\n': 'reject: bad app_id',
            'id=2100\napp_id=a.b.c\nname=a\nexec=/a\n' + '#' * 4096: 'reject: unreadable or too large',
        }
        with tempfile.TemporaryDirectory() as work:
            path = Path(work) / 'x.conf'
            for text, expected in cases.items():
                path.write_text(text)
                result = subprocess.run([str(self.binary), 'check', str(path)], stdout=subprocess.PIPE, text=True)
                self.assertEqual((result.stdout, result.returncode), (expected + '\n', 0 if expected == 'ok' else 1))


@unittest.skipUnless(GXX, 'host g++ required')
class FileManagerPreload(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.build = tempfile.TemporaryDirectory(prefix='menuext-fm-build-')
        build = Path(cls.build.name)
        fixture = ROOT / 'tests/menuext-filemanager.cpp'
        cls.preload = build / 'bread-menuext.so'
        compile_cxx('-fPIC', '-fvisibility=hidden', '-shared', '-I', SOURCE, SOURCE / 'menuext.cpp',
                    '-ldl', '-lpthread', '-o', cls.preload)
        compile_cxx('-fPIC', '-shared', '-DSTUB_LIBRARY', fixture, '-o', build / 'libfmstub.so')
        compile_cxx(fixture, '-L', build, '-lfmstub', '-Wl,-rpath,' + str(build), '-o', build / 'filemanager')
        for name in ('baker', 'appmenu'):
            shutil.copy2(build / 'filemanager', build / name)
        # appmenu's AppMenuConfig, which the preload interposes.
        menu = build / 'menu'
        menu.mkdir()
        appmenu = ROOT / 'tests/menuext-appmenu.cpp'
        compile_cxx('-fPIC', '-shared', '-DSTUB_LIBRARY', appmenu, '-o', menu / 'libappmenustub.so')
        compile_cxx(appmenu, '-L', menu, '-lappmenustub', '-Wl,-rpath,' + str(menu), '-o', menu / 'appmenu')
        # A firmware without AppConfig::get_extensions: one real function missing.
        noext = build / 'noext'
        noext.mkdir()
        compile_cxx('-fPIC', '-shared', '-DSTUB_LIBRARY', '-DNO_GET_EXTENSIONS', fixture, '-o', noext / 'libfmstub.so')
        compile_cxx('-DNO_GET_EXTENSIONS', fixture, '-L', noext, '-lfmstub', '-Wl,-rpath,' + str(noext),
                    '-o', noext / 'filemanager')
        symbols = subprocess.run(['nm', '-D', '--defined-only', str(build / 'libfmstub.so')],
                                 check=True, stdout=subprocess.PIPE, text=True).stdout
        preload = subprocess.run(['nm', '-D', '--defined-only', str(cls.preload)],
                                 check=True, stdout=subprocess.PIPE, text=True).stdout
        for symbol in ('_ZN18MainMenuAppsConfig21getDefaultAppsConfigsB5cxx11Ev',
                       '_Z26GetModelNameStringInternalB5cxx119ModelType',
                       '_ZNK9AppConfig14get_extensionsB5cxx11Ev',
                       '_ZN8hwcommon21DBusActivityMngrProxy18launchWithArgumentERKiRKNSt7__cxx1112'
                       'basic_stringIcSt11char_traitsIcESaIcEEEbb'):
            assert re.search(r' T ' + re.escape(symbol) + '$', symbols, re.M), symbol
            if 'get_extensions' not in symbol:
                assert re.search(r' T ' + re.escape(symbol) + '$', preload, re.M), symbol

    @classmethod
    def tearDownClass(cls):
        cls.build.cleanup()

    def setUp(self):
        self.work = tempfile.TemporaryDirectory(prefix='menuext-fm-')
        self.addCleanup(self.work.cleanup)
        root = Path(self.work.name)
        os.chmod(root, 0o755)
        self.parent = root / 'bread-menu'
        self.registry = self.parent / 'apps.d'
        self.system = root / 'system/apps.d'
        self.status = root / 'status'
        for directory in (self.parent, self.registry, self.system.parent, self.system, self.status):
            directory.mkdir(mode=0o755)
            os.chmod(directory, 0o755)
        # A private state directory arms the launchers' start guard.
        self.state = self.parent / 'state'
        self.state.mkdir(mode=0o700)
        os.chmod(self.state, 0o700)
        (self.parent / 'allow-unpinned').touch()

    def conf(self, name, ident, extensions=None, mode=None, directory=None, app_id=None, extra=''):
        text = f'id={ident}\napp_id={app_id or f"org.example.app{ident}"}\nname=app {ident}\nexec=/opt/bin/app{ident}\n'
        text += extra
        if extensions is not None:
            text += f'extensions={extensions}\n'
        if mode is not None:
            text += f'extensions_mode={mode}\n'
        path = (directory or self.registry) / name
        path.write_text(text)
        os.chmod(path, 0o644)

    def run_as(self, name, variant, *paths, **env):
        environment = {k: v for k, v in os.environ.items() if not k.startswith(('BREAD_MENUEXT', 'FM_'))}
        environment.update({'LD_PRELOAD': str(self.preload), 'BREAD_MENUEXT_DIR': str(self.registry),
                            'BREAD_MENUEXT_SYSTEM_DIR': str(self.system),
                            'BREAD_MENUEXT_STATUS_DIR': str(self.status)}, **env)
        result = subprocess.run([str(Path(self.build.name) / name), variant, *paths], env=environment,
                                stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, timeout=30)
        self.assertEqual(result.returncode, 0, result.stderr)
        return result.stdout.splitlines()

    @staticmethod
    def outcomes(lines):
        return [line.split()[1] if line.startswith('LAUNCH') else 'none'
                for line in lines if line.startswith(('LAUNCH', 'NOAPP'))]

    def status_text(self, process='filemanager'):
        return (self.status / f'bread-menuext.{process}.status').read_text()

    def standard_registry(self):
        self.conf('10-markdown.conf', 2100, '.MD|.txt')                 # .txt is stock: ignored
        self.conf('20-pdf.conf', 2101, '.pdf', 'override')
        self.conf('30-late.conf', 2102, '.md|.rtf')                     # .md already claimed
        self.conf('40-plain.conf', 2103)                                # no file types
        self.conf('50-system.conf', 2104, '.rtf', 'override', directory=self.system)

    def test_nls_launches_are_remapped(self):
        self.standard_registry()
        files = ['/media/a/notes.md', '/media/a/book.TXT', '/media/a/doc.pdf', '/media/a/x.rtf',
                 '/media/a/x.xyz', '/media/a/README', '/media/a/again.MD']
        lines = self.run_as('filemanager', 'nls', *files)
        self.assertEqual(self.outcomes(lines), ['2100', '3', '2101', '2104', 'none', 'none', '2100'])
        self.assertIn('LAUNCH 2100 content="/media/a/notes.md" 01', lines)
        lists = {line for line in lines if line.startswith('LIST')}
        self.assertEqual(lists, {'LIST _NLSBR20 .txt|.brf|.pdf|.md|.rtf'}, 'appended once, idempotently')
        status = self.status_text()
        self.assertIn('filemanager (unpinned, allowed)', status)
        self.assertIn('ignored .md from 2102; claimed by 2100', status)
        self.assertIn('override by 2104 replaces fallback 2102 for .rtf', status)
        self.assertIn('activity 3 -> 2100', status)
        self.assertFalse((self.state / 'filemanager.attempts').exists(), 'file manager must not use the start guard')
        self.assertNotIn('unconfirmed starts', status)
        self.assertNotIn('start guard', status)

    def test_commercial_ids_are_remapped(self):
        self.conf('10-doc.conf', 2100, '.doc|.odt')                     # .doc is the editor's
        self.conf('20-note.conf', 2101, '.note', 'override')
        lines = self.run_as('filemanager', '2.6', '/m/a.doc', '/m/b.odt', '/m/c.note', '/m/d.epub', '/m/e.txt',
                            FM_MODEL='_HWBT20')
        self.assertEqual(self.outcomes(lines), ['1', '2100', '2101', '3', '1'])
        self.assertIn('LAUNCH 2100 content=/m/b.odt 01', lines)

    def test_override_of_editor_and_notes_ids(self):
        self.conf('10-all.conf', 2100, '.doc|.note', 'override')
        lines = self.run_as('filemanager', '2.6', '/m/a.doc', '/m/b.note', FM_MODEL='_HWBT20')
        # The handler finds .doc in the editor list (ID 1) and .note in the book
        # reader list, where the override appended it; both are redirected.
        self.assertEqual(self.outcomes(lines), ['2100', '2100'])

    def test_without_recorded_model(self):
        self.conf('10-epub.conf', 2100, '.epub')    # stock on _HWBT20 only
        self.conf('20-md.conf', 2101, '.md')
        lines = self.run_as('filemanager', 'nls', '/m/a.md', FM_SKIP_MODEL='1')
        self.assertEqual(self.outcomes(lines), ['2101'], 'consistent across models')
        lines = self.run_as('filemanager', '2.6', '/m/a.epub', '/m/b.md', FM_SKIP_MODEL='1', FM_MODEL='_HWBT20')
        # .epub is remapped on _NLSBR20 but stock on _HWBT20: without a model the
        # fallback must not displace the stock book reader.
        self.assertEqual(self.outcomes(lines), ['3', '2101'])

    def test_missing_firmware_function_is_pass_through(self):
        self.standard_registry()
        lines = self.run_as('noext/filemanager', 'nls', '/media/a/notes.md', '/media/a/doc.pdf')
        self.assertEqual(self.outcomes(lines), ['none', '3'])
        self.assertIn('LIST _NLSBR20 .txt|.brf|.pdf', lines)
        self.assertIn('file manager functions not found; stock behaviour', self.status_text())

    def test_launchers_are_untouched(self):
        self.standard_registry()
        for name in ('baker', 'appmenu'):
            with self.subTest(process=name):
                lines = self.run_as(name, 'nls', '/media/a/notes.md', '/media/a/doc.pdf')
                self.assertEqual(self.outcomes(lines), ['none', '3'])
                self.assertIn('LIST _NLSBR20 .txt|.brf|.pdf', lines)
                self.assertFalse((self.status / 'bread-menuext.filemanager.status').exists())
        # baker runs the full launcher path, start guard included (appmenu injects
        # only from AppMenuConfig::parse_apps, which this fixture never calls).
        self.assertTrue((self.state / 'baker.attempts').exists(), 'launcher start guard still runs')

    def test_appmenu_parse_hooks_inject_once_first_and_return_the_real_result(self):
        self.standard_registry()
        lines = self.run_as('menu/appmenu', 'nls')
        self.assertEqual(lines, ['REAL parse 1', 'REAL parse_product 1', 'REAL parse_apps 1', 'RESULT parse 1',
                                 'REAL parse_product 1', 'RESULT parse_product 0',
                                 'REAL parse_apps 1', 'RESULT parse_apps 1'])
        self.assertEqual((self.state / 'appmenu.attempts').read_text().strip(), '1')
        self.assertIn('no activity maps found', self.status_text('appmenu'))

    def test_unpinned_file_manager_stays_stock(self):
        self.standard_registry()
        (self.parent / 'allow-unpinned').unlink()
        lines = self.run_as('filemanager', 'nls', '/media/a/notes.md', '/media/a/doc.pdf')
        self.assertEqual(self.outcomes(lines), ['none', '3'])
        self.assertIn('unrecognized filemanager', self.status_text())

    def test_disable_marker(self):
        self.standard_registry()
        (self.parent / 'disable').touch()
        lines = self.run_as('filemanager', 'nls', '/media/a/notes.md', '/media/a/doc.pdf')
        self.assertEqual(self.outcomes(lines), ['none', '3'])
        self.assertIn('disabled by', self.status_text())

    def test_invalid_entries_are_rejected(self):
        self.conf('10-bad.conf', 2100, '.md|.m d')
        self.conf('20-mode.conf', 2101, '.rtf', 'replace')
        self.conf('30-orphan.conf', 2102, None, 'override')
        self.conf('40-good.conf', 2103, '.odt')
        lines = self.run_as('filemanager', 'nls', '/m/a.md', '/m/b.rtf', '/m/c.odt')
        self.assertEqual(self.outcomes(lines), ['none', 'none', '2103'])
        status = self.status_text()
        self.assertIn('rejected 10-bad.conf: bad extension', status)
        self.assertIn('rejected 20-mode.conf: bad extensions_mode', status)
        self.assertIn('rejected 30-orphan.conf: extensions_mode without extensions', status)

    def test_registry_keys_and_ids(self):
        self.conf('10-managed.conf', 2100, '.md', app_id='com.example.Notes', extra='menu=App (1)\nservice=app_one\n')
        self.conf('11-nomenu.conf', 2101, '.a1', extra='menu=x\n')
        self.conf('12-service.conf', 2102, '.a2', extra='menu=x\nservice=App\n')
        self.conf('13-dup.conf', 2103, '.a3', extra='name=again\n')
        self.conf('14-old.conf', 2104, '.a4', app_id='org.bread.menutest.2104')
        self.conf('15-short.conf', 2105, '.a5', app_id='x')
        self.conf('16-space.conf', 2106, '.a6', app_id='org.ex ample.app')
        self.conf('17-firmware.conf', 2107, '.a7', app_id='com.humanware.app', extra='menu=x\nservice=x\n')
        self.conf('19-service.conf', 2109, '.a9', extra='service=app_nine\n')  # policy only
        exts = ('md', 'a1', 'a2', 'a3', 'a4', 'a5', 'a6', 'a7', 'a9')
        lines = self.run_as('filemanager', 'nls', *(f'/m/f.{x}' for x in exts))
        self.assertEqual(self.outcomes(lines), ['2100', 'none', 'none', 'none', '2104', '2105', 'none', 'none', '2109'])
        status = self.status_text()
        for name, why in (('11-nomenu', 'menu without service'), ('12-service', 'bad service'),
                          ('13-dup', 'duplicate key name'), ('16-space', 'bad app_id'), ('17-firmware', 'bad app_id')):
            self.assertIn(f'rejected {name}.conf: {why}', status)

    def test_an_entry_without_id_uses_its_allocated_number(self):
        ids = Path(self.work.name) / 'ids'
        ids.write_text('2000 com.example.notes\n2001 com.example.gone\n')
        for name, app_id, extension in (('10-notes.conf', 'com.example.notes', '.md'), ('20-new.conf', 'com.example.new', '.rtf')):
            (self.registry / name).write_text(f'app_id={app_id}\nname=x\nexec=/opt/bin/x\nextensions={extension}\n')
        # An id= the table gives another app is refused, whichever file sorts first.
        self.conf('05-early.conf', 2000, '.a1', app_id='com.example.early')
        self.conf('30-late.conf', 2000, '.a2', app_id='com.example.late')
        (self.system / 'sys.conf').write_text('app_id=com.example.sys\nname=x\nexec=/opt/bin/x\nextensions=.a3\n')
        lines = self.run_as('filemanager', 'nls', '/m/a.md', '/m/b.rtf', '/m/c.a1', '/m/d.a2', '/m/e.a3',
                            BREAD_MENUEXT_IDS=str(ids))
        self.assertEqual(self.outcomes(lines), ['2000', 'none', 'none', 'none', 'none'])
        status = self.status_text()
        self.assertIn('rejected 20-new.conf: no activity number; run bread-menu sync', status)
        self.assertIn('rejected 05-early.conf: id 2000 is allocated to com.example.notes', status)
        self.assertIn('rejected 30-late.conf: id 2000 is allocated to com.example.notes', status)
        self.assertIn('rejected sys.conf: system registry entries need id=', status)

    def test_no_claims_is_pass_through(self):
        self.conf('10-plain.conf', 2100)
        lines = self.run_as('filemanager', 'nls', '/m/a.md', '/m/b.pdf')
        self.assertEqual(self.outcomes(lines), ['none', '3'])
        self.assertIn('0 application(s) claim 0 extension(s)', self.status_text())


if __name__ == '__main__':
    unittest.main()
