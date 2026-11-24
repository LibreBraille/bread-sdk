"""Fuzzes app_ids and the activity number table through bread-menu and the preload's parser.

BREAD_FUZZ_CASES sets the number of generated registry files (default 1500) and
BREAD_FUZZ_ROUNDS the number of sync rounds (default 2); the seed is fixed."""
import os
from pathlib import Path
import random
import re
import shutil
import subprocess
import tempfile
import unittest
import xml.etree.ElementTree as ElementTree

import sanitizers
import test_menu_sync
from test_menu_sync import APPS_D, SCRIPT, STATE, SyncBase

ROOT = Path(__file__).resolve().parents[1]
GXX = shutil.which('g++')
CASES = int(os.environ.get('BREAD_FUZZ_CASES', '1500'))
ROUNDS = int(os.environ.get('BREAD_FUZZ_ROUNDS', '2'))
VALID = re.compile(rb'[A-Za-z0-9._-]{1,96}\Z')
RESERVED = {(1000, b'org.librebraille.DevelopmentTools'), (1001, b'org.librebraille.PackageManager'),
            (1002, b'org.bread.menutest.1002'), (1003, b'org.bread.menutest.1003'), (1004, b'org.librebraille.BrailleShell')}
PIECES = [b'.', b'..', b'-', b'_', b'"', b'<', b'>', b'&', b"'", b' ', b'\t', b'$', b'`', b';', b'|', b'\\', b'/',
          b'\x00', b'\r', b'\n', b'=', b'#', 'é'.encode(), '‮'.encode(), b'\xff', b'\xc3', b'\x80',
          b'com.humanware.', b'COM.HUMANWARE.', b'com.Humanware.', b'com.humanware', b'org.bread.menutest.', b'org.example.']


def app_id(rng):
    kind = rng.randrange(7)
    if kind == 6:  # the reserved table's own names
        return rng.choice([b'org.librebraille.DevelopmentTools', b'org.librebraille.PackageManager', b'org.bread.menutest.1002',
                           b'org.bread.menutest.1003', b'org.librebraille.BrailleShell'])
    if kind == 0:
        return bytes(rng.randrange(256) for _ in range(rng.randrange(201)))
    if kind == 1:
        return bytes(rng.randrange(32, 127) for _ in range(rng.randrange(201)))
    if kind == 2:  # near the length limit
        return bytes(rng.choice(b'abcXYZ019._-') for _ in range(rng.randrange(90, 100)))
    text = b''
    while len(text) < rng.randrange(1, 120):
        text += rng.choice(PIECES) if rng.random() < 0.4 else bytes(rng.choice(b'abcdefXYZ0189') for _ in range(rng.randrange(1, 8)))
    return text[:200]


def xml(text):
    # The firmware's files hold a <version> element before the main one.
    return ElementTree.fromstring('<file>' + text + '</file>')


def registry_text(rng, value):
    text = b'app_id=' + value + b'\nname=fuzz\nexec=/opt/bin/fuzz\n'
    if rng.random() < 0.5:
        text = b'id=%d\n' % rng.choice((99, 100, 999, 1000, 1001, 1002, 1003, 1004, 1005, 1500, 1999, 2000, 65535, 65536)) + text
    if rng.random() < 0.5:
        text += b'menu=fuzz\nservice=fuzz\n'
    return text


@unittest.skipUnless(GXX and shutil.which('sh') and shutil.which('awk'), 'needs g++, sh and awk')
class AppIdFuzz(SyncBase):
    @classmethod
    def setUpClass(cls):
        cls.build = tempfile.TemporaryDirectory(prefix='app-id-fuzz-')
        cls.harness = Path(cls.build.name) / 'menuext-logic'
        source = ROOT / 'menuext/source'
        subprocess.run([GXX, '-std=c++17', '-O1', *sanitizers.flags(), '-I', str(source), str(ROOT / 'tests/menuext-logic.cpp'),
                        str(source / 'menuext.cpp'), '-ldl', '-lpthread', '-o', str(cls.harness)], check=True, capture_output=True)

    @classmethod
    def tearDownClass(cls):
        cls.build.cleanup()

    def native(self, *arguments, env=None):
        result = subprocess.run([str(self.harness), *map(str, arguments)], capture_output=True, timeout=120,
                                env=dict(sanitizers.ENVIRONMENT, **(env or {})))
        self.assertEqual(result.returncode, 0, result.stderr[-2000:])
        return result.stdout

    def test_both_validators_agree_on_random_registry_files(self):
        rng = random.Random(20261124)
        work = Path(tempfile.mkdtemp(dir=self.work.name))
        paths, values = [], []
        for n in range(CASES):
            value = app_id(rng)
            path = work / f'{n}.conf'
            path.write_bytes(registry_text(rng, value))
            path.chmod(0o644)
            paths.append(path)
            values.append(value)
        native = self.native('check-all', *paths).decode('latin-1').split('\n')[:-1]
        self.assertEqual(len(native), CASES)
        accepted = 0
        for n, (path, value) in enumerate(zip(paths, values)):
            # BusyBox sh and its applets for a share of the cases, sh for the rest.
            _, shell, tools = test_menu_sync.VARIANTS[-1] if n % 8 == 0 else test_menu_sync.VARIANTS[0]
            shell_result = subprocess.run([*shell, str(SCRIPT), 'check', str(path)], capture_output=True, timeout=30,
                                          env=dict(os.environ, **tools))
            verdict = shell_result.stdout.decode('latin-1').strip()
            with self.subTest(app_id=value):
                self.assertEqual(verdict == 'ok', native[n] == 'ok', (verdict, native[n]))
                self.assertEqual(shell_result.returncode, 0 if verdict == 'ok' else 1)
                # A newline ends the app_id line; what follows is more lines.
                line = value.split(b'\n', 1)[0]
                if native[n] == 'ok':
                    accepted += 1
                    self.assertTrue(VALID.match(line) and not line.startswith(b'com.humanware.'), value)
                    number = re.match(rb'id=([0-9]+)\n', path.read_bytes())
                    if number and 1000 <= int(number.group(1)) <= 1999:
                        self.assertIn((int(number.group(1)), line), RESERVED)
                elif b'\n' not in value and VALID.match(value) and not value.startswith(b'com.humanware.'):
                    self.assertNotEqual(native[n], 'reject: bad app_id', value)
        self.assertGreater(accepted, CASES // 20)

    def accepted_ids(self, rng, count):
        ids = set()
        while len(ids) < count:
            value = app_id(rng) if rng.random() < 0.5 else bytes(rng.choice(b'abcXYZ019._-') for _ in range(rng.randrange(1, 97)))
            if VALID.match(value) and not value.startswith(b'com.humanware.'):
                ids.add(value.decode())
        return sorted(ids)

    def test_accepted_app_ids_give_well_formed_menus_and_both_sides_refuse_the_same_duplicates(self):
        rng = random.Random(7)
        for round_ in range(ROUNDS):
            with self.subTest(round=round_):
                self.fresh()
                ids = self.accepted_ids(rng, 40)
                for n, value in enumerate(ids):
                    text = f'app_id={value}\nname=fuzz {n}\nexec=/opt/bin/fuzz{n}\nmenu=fuzz {n}\nservice=s{n}\n'
                    if n % 7 == 0:
                        text = f'id={3000 + n}\n' + text
                    self.conf(f'{n:03d}.conf', text)
                # Duplicates: an app_id again, and an explicit id again.
                self.conf('900.conf', f'app_id={ids[3]}\nname=dup\nexec=/opt/bin/dup\nmenu=dup\nservice=dup_app\n')
                self.conf('901.conf', f'id=3000\napp_id=org.example.dup\nname=dup\nexec=/opt/bin/dup\nmenu=dup\nservice=dup_id\n')
                self.sync(expect=4)
                status = self.status()
                self.assertIn('conf 900.conf skipped duplicate id or app_id', status)
                self.assertIn('conf 901.conf skipped duplicate id or app_id', status)
                for menu in ('mnt/profile/appmenu.xml', 'mnt/profile/userprofile/appmenu.xml'):
                    tree = xml(self.read(menu))
                    rows = [app.get('id') for app in tree.iter('app')]
                    self.assertEqual(sorted(rows), sorted(ids + ['com.humanware.clock']), menu)
                installed = {}
                for n, value in enumerate(ids):
                    config = xml(self.read(f'mnt/profile/appsConfigs/s{n}.xml')).find('app')
                    self.assertEqual(config.get('id'), value)
                    installed[(int(self.read(f'{STATE}/apps/s{n}/activity')), value)] = n
                # Every file stays where generated files belong.
                allowed = ('usr/bin/bread-s', 'mnt/profile/appsConfigs/s', 'etc/dbus-1/system.d/s', 'mnt/profile/appmenu.xml',
                           'mnt/profile/userprofile/appmenu.xml', STATE + '/', APPS_D + '/', 'etc/sw-versions',
                           'etc/ssh-unlock-model', 'etc/init.d/', 'proc/', 'usr/bin/dbus-send', 'opt/lib/bread-menuext/')
                for name in self.snapshot():
                    self.assertTrue(name.startswith(allowed), name)
                snapshot = self.snapshot()
                self.sync(expect=4)
                self.assertEqual(self.snapshot(), snapshot)
                # The preload loads the same activities, refusing the same duplicates.
                loaded = self.native('load', self.root / APPS_D, env={'BREAD_MENUEXT_IDS': str(self.root / test_menu_sync.IDS)})
                pairs = {(int(line.split(' ', 1)[0]), line.split(' ', 1)[1]) for line in loaded.decode().splitlines()}
                self.assertEqual(pairs, set(installed))

    def test_a_garbage_activity_table_is_repaired(self):
        rng = random.Random(11)
        for round_ in range(ROUNDS):
            with self.subTest(round=round_):
                self.fresh()
                for name in ('a', 'b', 'c'):
                    self.conf(name + '.conf', f'app_id=org.example.{name}\nname={name}\nexec=/opt/bin/{name}\n')
                table = self.root / test_menu_sync.IDS
                table.parent.mkdir(parents=True, exist_ok=True)
                lines = [b'2000 org.example.a', b'2000 org.example.b', b'99999999 org.example.c', b'0 org.example.c',
                         b'2001 org.example.a', b'65536 x', b'2002', b' 2003 y', b'2004  z']
                lines += [bytes(rng.randrange(256) for _ in range(rng.randrange(40))) for _ in range(30)]
                rng.shuffle(lines)
                table.write_bytes(b'\n'.join(lines))
                loaded = self.native('load', self.root / APPS_D, env={'BREAD_MENUEXT_IDS': str(table)})
                self.assertEqual(len(set(line.split()[0] for line in loaded.decode('latin-1').splitlines())),
                                 len(loaded.splitlines()), 'the preload loads no number twice')
                result = self.run_menu('sync')
                self.assertIn(result.returncode, (0, 4), result.stderr)
                rows = [line.split(' ') for line in self.read(test_menu_sync.IDS).splitlines()]
                numbers = [int(number) for number, _ in rows]
                self.assertEqual(sorted(name for _, name in rows), ['org.example.a', 'org.example.b', 'org.example.c'])
                self.assertEqual(len(set(numbers)), 3)
                self.assertTrue(all(2000 <= number <= 65535 for number in numbers), numbers)
                snapshot = self.snapshot()
                self.sync()
                self.assertEqual(self.snapshot(), snapshot)


if __name__ == '__main__':
    unittest.main()
