"""Boot-patched executables must remain eligible for menu registration."""
import hashlib
import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
FILEMANAGER = {
    '03afe62d19eda785807ae716c45e43629a93c327c816713fc826c073d33554f4': 'nls-3.0.1',
    '2e1ac52c67d789e5f789af281dc1b4da0b18edcd12386856df1c68fb033148f1': 'nls-3.1.0',
    '654f7090728f71162d962fe68bcaaee24b200239dbd1738fb0f23d2e6351e189': 'commercial-2.6',
}


def pinned():
    source = (ROOT / 'packages/menuext/source/menuext.cpp').read_text()
    block = source.split('constexpr Pin pins[] = {', 1)[1].split('};', 1)[0]
    return dict(re.findall(r'\{"([0-9a-f]{64})",\s*"([^"]+)"\}', block))


class MenuExtensionPins(unittest.TestCase):
    def test_boot_patch_outputs_are_recognized(self):
        source = (ROOT / 'packages/menuext/source/menuext.cpp').read_text()
        pins = source.split('constexpr Pin pins[] = {', 1)[1].split('};', 1)[0]
        hashes = set(re.findall(r'"([0-9a-f]{64})"', pins))
        targets = source.split('constexpr ExeTarget exe_targets[] = {', 1)[1].split('};', 1)[0]
        targets = dict(re.findall(r'\{"([0-9a-f]{64})",\s*([^\n]+)\},', targets))
        manifests = list((ROOT / 'packages/menuext/package/patches').glob('*/manifest'))
        self.assertTrue(manifests)
        for manifest in manifests:
            for line in manifest.read_text().splitlines():
                if not line or line.startswith('#'):
                    continue
                name, target, kind, original, patched, *_ = line.split()
                if kind != 'exec':
                    continue
                with self.subTest(firmware=manifest.parent.name, executable=target):
                    self.assertIn(original, hashes)
                    self.assertIn(patched, hashes,
                                  'boot hook produces an executable rejected by the menu extension')
                    if original in targets:
                        self.assertEqual(targets.get(patched), targets[original],
                                         'patched executable must preserve exact map scope')

    def test_stock_file_managers_are_pinned(self):
        pins = pinned()
        for sha, firmware in FILEMANAGER.items():
            self.assertEqual(pins.get(sha), firmware + ' filemanager')
        self.assertEqual({sha for sha, label in pins.items() if 'filemanager' in label}, set(FILEMANAGER))
        hook = (ROOT / 'packages/menuext/package/boot-hook').read_text()
        listed = hook.split("filemanager_sha='", 1)[1].split("'", 1)[0].split()
        self.assertEqual(set(listed), set(FILEMANAGER), 'boot hook and preload must pin the same file managers')


# The reader shells: dash-like sh, bash --posix (the Mantis /bin/sh) and BusyBox sh.
SHELLS = ([['sh']] + ([['bash', '--posix']] if shutil.which('bash') else [])
          + ([['busybox', 'sh']] if shutil.which('busybox') else []))


@unittest.skipUnless(shutil.which('gcc') and shutil.which('sha256sum') and os.path.exists('/bin/bash'),
                     'needs gcc, sha256sum and bash')
class FileManagerWrapping(unittest.TestCase):
    """The boot hook wraps filemanager only when its hash is pinned.

    Runs under sh and, when installed, BusyBox sh (the reader's shell)."""

    def run_hook(self, shell, filemanager_bytes, pin_fixture, menu_sync=None, disabled=False, loadable=True):
        work = Path(tempfile.mkdtemp(prefix='hook-', dir=self.work.name))
        library = work / 'menuext.so'
        source = work / 'empty.c'
        source.write_text('int bread_menuext_fixture;\n')
        if loadable:
            subprocess.run(['gcc', '-shared', '-fPIC', str(source), '-o', str(library)], check=True)
        else:
            library.write_bytes(b'not a shared object')
        gate = work / 'allowed.sh'
        gate.write_text('bread_boot_allowed() { return 0; }\n')
        bin_dir, fake, log = work / 'usr/bin', work / 'fake', work / 'mounts.log'
        bin_dir.mkdir(parents=True)
        fake.mkdir()
        for name in ('baker', 'appmenu'):
            (bin_dir / name).write_bytes(b'stock ' + name.encode())
        (bin_dir / 'filemanager').write_bytes(filemanager_bytes)
        # A bind mount is emulated by copying the source over the target (keeping
        # the stock bytes aside) and umount restores them, so stop's cmp checks
        # see what they would see on the reader.
        tools = {
            'mount': f'echo "mount $*" >>"{log}"\n'
                     '[ "$1" = --bind ] || exit 1\n'
                     '[ -e "$3.stock" ] || cp "$3" "$3.stock"\n'
                     'cp "$2" "$3"\n',
            'umount': f'echo "umount $*" >>"{log}"\n'
                      '[ -e "$1.stock" ] && mv -f "$1.stock" "$1"\n'
                      'exit 0\n',
        }
        for name, body in tools.items():
            (fake / name).write_text('#!/bin/sh\n' + body)
            (fake / name).chmod(0o755)
        if menu_sync is not None:
            # Stands in for bread-menu: notes the call in the mount log, then exits with menu_sync.
            sync = work / 'opt/lib/bread-menuext/bread-menu'
            sync.parent.mkdir(parents=True)
            sync.write_text(f'echo "sync $*" >>"{log}"\nexit {menu_sync}\n')
        if disabled:
            (work / 'opt/etc/bread-menu').mkdir(parents=True, exist_ok=True)
            (work / 'opt/etc/bread-menu/disable').touch()
        script =(ROOT / 'packages/menuext/package/boot-hook').read_text()
        script = script.replace('/usr/lib/bread-boot/allowed.sh', str(gate))
        script = script.replace('/opt/lib/bread-menuext/bread-menuext.so', str(library))
        script = script.replace('/opt', str(work / 'opt')).replace('/run/bread-menuext', str(work / 'run'))
        script = script.replace('/usr/bin/', str(bin_dir) + '/').replace('/etc/sw-versions', str(work / 'sw-versions'))
        if pin_fixture:
            # The real pinned binaries are firmware; substitute this fixture's hash for one pin.
            fixture = hashlib.sha256(filemanager_bytes).hexdigest()
            script = script.replace(next(iter(FILEMANAGER)), fixture)
        # Functions, not PATH: BusyBox sh runs its own mount/umount applets first.
        shebang, rest = script.split('\n', 1)
        script = f'{shebang}\nmount() {{ "{fake}/mount" "$@"; }}\numount() {{ "{fake}/umount" "$@"; }}\n{rest}'
        hook = work / 'hook'
        hook.write_text(script)
        env = dict(os.environ)
        logs = {}
        for action in ('start', 'stop'):
            subprocess.run([*shell, str(hook), action], check=True, env=env,
                           stdout=subprocess.PIPE, stderr=subprocess.PIPE)
            lines = log.read_text().splitlines() if log.exists() else []
            logs[action] = [line.split()[0] + ' ' + line.split()[-1].rsplit('/', 1)[-1] for line in lines]
            log.unlink(missing_ok=True)
            if action == 'start':
                started = {name: (bin_dir / name).read_bytes() for name in ('baker', 'appmenu', 'filemanager')}
        return work, logs, started, (bin_dir / 'filemanager').read_bytes()

    def setUp(self):
        self.work = tempfile.TemporaryDirectory(prefix='menuext-hook-')
        self.addCleanup(self.work.cleanup)

    def test_unpinned_file_manager_stays_stock(self):
        for shell in SHELLS:
            with self.subTest(shell=' '.join(shell)):
                work, logs, started, after = self.run_hook(shell, b'some other file manager', pin_fixture=False)
                self.assertEqual(logs['start'], ['mount baker', 'mount appmenu'])
                self.assertEqual(started['filemanager'], b'some other file manager')
                self.assertFalse((work / 'run/wrap-filemanager').exists())
                self.assertEqual(logs['stop'], ['umount baker', 'umount appmenu'])
                self.assertEqual(after, b'some other file manager')

    def test_pinned_file_manager_is_wrapped(self):
        for shell in SHELLS:
            with self.subTest(shell=' '.join(shell)):
                work, logs, started, after = self.run_hook(shell, b'stock file manager', pin_fixture=True)
                self.assertEqual(logs['start'], ['mount baker', 'mount appmenu', 'mount filemanager'])
                run = work / 'run'
                wrapper = (run / 'wrap-filemanager').read_bytes()
                self.assertEqual(started['filemanager'], wrapper, 'filemanager is bound to its wrapper')
                self.assertIn(b'menuext.so', wrapper)
                self.assertIn(f'exec {run}/bin/filemanager "$@"'.encode(), wrapper)
                self.assertEqual((run / 'bin/filemanager').read_bytes(), b'stock file manager')
                self.assertEqual(logs['stop'], ['umount baker', 'umount appmenu', 'umount filemanager'])
                self.assertEqual(after, b'stock file manager', 'stop restores the stock file manager')

    def test_menu_sync_runs_before_the_wrappers_mount(self):
        for shell in SHELLS:
            for code in (0, 1, 4):
                with self.subTest(shell=' '.join(shell), exit=code):
                    work, logs, started, _ = self.run_hook(shell, b'unpinned', pin_fixture=False, menu_sync=code)
                    self.assertEqual(logs['start'], ['sync --boot', 'mount baker', 'mount appmenu'],
                                     'a failing sync still mounts the wrappers')
                    self.assertTrue((work / 'opt/etc/bread-menu/apps.d').is_dir(), 'sync runs after the registry exists')
                    self.assertEqual(logs['stop'], ['umount baker', 'umount appmenu'])

    def test_missing_menu_sync_is_skipped(self):
        for shell in SHELLS:
            with self.subTest(shell=' '.join(shell)):
                _, logs, _, _ = self.run_hook(shell, b'unpinned', pin_fixture=False)
                self.assertEqual(logs['start'], ['mount baker', 'mount appmenu'])

    def test_stock_fallback_boots_never_sync(self):
        for shell in SHELLS:
            for case in ('disabled', 'loader'):
                with self.subTest(shell=' '.join(shell), case=case):
                    _, logs, started, _ = self.run_hook(shell, b'unpinned', pin_fixture=False, menu_sync=0,
                                                        disabled=case == 'disabled', loadable=case != 'loader')
                    self.assertEqual(logs['start'], [])
                    self.assertEqual(started['baker'], b'stock baker')

if __name__ == '__main__':
    unittest.main()
