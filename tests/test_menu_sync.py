"""bread-menu sync: generated menu apps, their removal, and the migration from integrate.sh.

Every case runs against a disposable --root tree under sh, bash --posix (the
Mantis /bin/sh) and, when installed, BusyBox sh with only BusyBox applets
(through BREAD_MENU_TEST_PATH), as on the readers. The mount table is faked
with ROOT/proc/mounts or BREAD_MENU_MOUNTS.
"""
import atexit
import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile
import unittest

from test_menuext_pins import SHELLS


def applet_directory():
    """A directory of BusyBox applet links, or None without BusyBox."""
    busybox = shutil.which('busybox')
    if not busybox:
        return None
    directory = tempfile.mkdtemp(prefix='menu-sync-applets-')
    atexit.register(shutil.rmtree, directory, True)
    applets = subprocess.run([busybox, '--list'], capture_output=True, text=True, check=True).stdout.split()
    for applet in applets:
        os.symlink(busybox, os.path.join(directory, applet))
    return directory


APPLETS = applet_directory()
# (label, shell command, extra environment)
VARIANTS = [(' '.join(shell), shell, {}) for shell in SHELLS if shell != ['busybox', 'sh']]
if shutil.which('bash') and ['bash', '--posix'] not in SHELLS:
    VARIANTS.append(('bash --posix', ['bash', '--posix'], {}))
if APPLETS:
    VARIANTS.append(('busybox sh + applets', ['busybox', 'sh'], {'BREAD_MENU_TEST_PATH': APPLETS}))

BASE = Path(__file__).resolve().parents[1]
SCRIPT = BASE / 'menuext/package/bread-menu'
FIXTURES = BASE / 'tests/fixtures'
LEGACY = {
    'package-manager': FIXTURES / 'legacy-package-manager-integrate.sh',
}
LEGACY_STOCK = FIXTURES / 'legacy-package-manager-stock-integrate.sh'
MENU = ('<version>0.60</version>\n<appmenu>\n<product id="_APHQT40">\n'
        '<app id="com.humanware.clock"/>\n</product>\n</appmenu>\n')
PM = ('id=1001\napp_id=org.librebraille.PackageManager\nname=package manager\n'
      'exec=/opt/bin/bread-app-run /opt/lib/package-manager/package-manager --daemon\n'
      'menu=package manager\nservice=package_manager\n')
BS = ('id=1004\napp_id=org.librebraille.BrailleShell\nname=braille shell\n'
      'exec=/opt/bin/bread-app-run /opt/lib/braille-shell/braille-shell --daemon\n'
      'menu=braille shell\nservice=braille_shell\n')
PM_APP, BS_APP = 'org.librebraille.PackageManager', 'org.librebraille.BrailleShell'
# The app_id Braille Shell had before bread-menuext 0.3-1.
IDS = 'opt/var/lib/bread-menu/ids'
# Braille Shell as shipped: service= without menu=, so only its D-Bus policy.
BS_SERVICE = BS.replace('menu=braille shell\n', '')
# Braille Shell's entry under a number outside the reserved block, for other app_ids.
BS2 = BS.replace('id=1004', 'id=2004')
BS_POLICY = ('<!DOCTYPE busconfig PUBLIC "-//freedesktop//DTD D-BUS Bus Configuration 1.0//EN"\n'
             ' "http://www.freedesktop.org/standards/dbus/1.0/busconfig.dtd">\n<busconfig>\n'
             '  <policy user="root">\n    <allow own="com.humanware.app.braille_shell"/>\n'
             '    <allow send_destination="com.humanware.app.braille_shell"/>\n'
             '    <allow receive_sender="com.humanware.app.braille_shell"/>\n  </policy>\n</busconfig>\n')
PM_ROW = ('<app id="org.librebraille.PackageManager" xml="package_manager.xml" name="package manager" '
          'locName="package manager" active="true" optional="true" switchToOnBoot="false" bootFlags="3"/>')
BS_ROW = ('<app id="org.librebraille.BrailleShell" xml="braille_shell.xml" name="braille shell" '
          'locName="braille shell" active="true" optional="true" switchToOnBoot="false" bootFlags="3"/>')
GENERATED = {
    'braille_shell': ('usr/bin/bread-braille-shell', 'mnt/profile/appsConfigs/braille_shell.xml',
                      'etc/dbus-1/system.d/braille-shell.conf'),
    'package_manager': ('usr/bin/bread-package-manager', 'mnt/profile/appsConfigs/package_manager.xml',
                        'etc/dbus-1/system.d/package-manager.conf'),
}
STATE = 'opt/var/lib/bread-menu'
APPS_D = 'opt/etc/bread-menu/apps.d'


def each_shell(test):
    """Runs the test body once per shell, each time in a fresh tree."""
    def run(self):
        for label, shell, tools in VARIANTS:
            with self.subTest(shell=label):
                self.shell, self.tools = shell, tools
                self.fresh()
                test(self)
    run.__name__ = test.__name__
    return run


@unittest.skipUnless(shutil.which('sh') and shutil.which('awk'), 'needs a POSIX shell and awk')
class SyncBase(unittest.TestCase):
    shell = ['sh']
    tools = {}

    def setUp(self):
        self.work = tempfile.TemporaryDirectory(prefix='menu-sync-')
        self.addCleanup(self.work.cleanup)
        self.count = 0
        self.fresh()

    def fresh(self, firmware='Braille_Reader 2.6.0_build5120', model='_APHQT40', menu=MENU):
        self.count += 1
        self.root = Path(self.work.name) / f'root{self.count}'
        for name in ('usr/bin', 'usr/sbin', 'etc/init.d', 'mnt/profile/userprofile', 'mnt/profile/appsConfigs',
                     'opt/lib/bread-menuext', APPS_D, 'proc'):
            (self.root / name).mkdir(parents=True)
        (self.root / APPS_D).chmod(0o755)
        (self.root / 'opt/lib/bread-menuext/bread-menuext.so').touch()
        (self.root / 'etc/init.d/S61bread-menuext').touch()
        (self.root / 'etc/sw-versions').write_text(firmware + '\n')
        (self.root / 'etc/ssh-unlock-model').write_text(model + '\n')
        self.menu = menu
        for name in ('appmenu.xml', 'userprofile/appmenu.xml'):
            (self.root / 'mnt/profile' / name).write_text(menu)
        (self.root / 'proc/mounts').write_text('rootfs / rootfs rw 0 0\n/dev/root / ext4 rw,relatime 0 0\n')
        self.reload_log = self.root / 'dbus.log'
        self.executable('usr/bin/dbus-send', f'echo "$*" >>"{self.reload_log}"')

    def executable(self, name, body):
        path = self.root / name
        path.write_text('#!/bin/sh\n' + body + '\n')
        path.chmod(0o755)

    def conf(self, name, text, directory=APPS_D):
        path = self.root / directory / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.parent.chmod(0o755)
        path.write_text(text)
        path.chmod(0o644)
        return path

    def run_menu(self, *arguments, env=None, root=True):
        environment = dict(os.environ)
        environment.pop('BREAD_MENU_MOUNTS', None)
        environment.update(self.tools)
        environment.update(env or {})
        command = [*self.shell, str(SCRIPT), *arguments]
        if root:
            command += ['--root', str(self.root)]
        return subprocess.run(command, capture_output=True, text=True, env=environment, timeout=120)

    def sync(self, *arguments, expect=0, env=None):
        result = self.run_menu('sync', *arguments, env=env)
        self.assertEqual(result.returncode, expect, f'stdout: {result.stdout}\nstderr: {result.stderr}\n'
                                                    f'status: {self.status()}')
        return result

    def status(self):
        path = self.root / 'tmp/bread-menuext.sync.status'
        return path.read_text() if path.exists() else ''

    def read(self, relative):
        return (self.root / relative).read_text()

    def exists(self, relative):
        return (self.root / relative).exists()

    def snapshot(self, root=None):
        """Bytes, modes and identities of every file a sync could touch."""
        root = root or self.root
        result = {}
        for path in sorted(root.rglob('*')):
            relative = path.relative_to(root).as_posix()
            if relative.startswith(('tmp/', STATE + '/lock')) or relative == 'dbus.log' or not path.is_file():
                continue
            stat = path.stat()
            result[relative] = (path.read_bytes(), stat.st_mode, stat.st_ino, stat.st_mtime_ns)
        return result

    def contents(self, root=None):
        return {name: value[:2] for name, value in self.snapshot(root).items()}

    def assert_installed(self, service, row):
        launcher, config, policy = GENERATED[service]
        self.assertTrue(self.exists(launcher))
        self.assertEqual((self.root / launcher).stat().st_mode & 0o777, 0o755)
        self.assertEqual((self.root / config).stat().st_mode & 0o777, 0o644)
        self.assertIn(f'com.humanware.app.{service}', self.read(policy))
        for menu in ('mnt/profile/appmenu.xml', 'mnt/profile/userprofile/appmenu.xml'):
            self.assertEqual(self.read(menu).splitlines().count(row), 1, menu)
        self.assertTrue(self.exists(f'{STATE}/apps/{service}/installed'))

    def assert_absent(self, service):
        for relative in GENERATED[service]:
            self.assertFalse(self.exists(relative), relative)
        self.assertFalse(self.exists(f'{STATE}/apps/{service}'))

    def assert_policy_only(self, service='braille_shell', app_id='org.librebraille.BrailleShell'):
        launcher, config, policy = GENERATED[service]
        self.assertFalse(self.exists(launcher), launcher)
        self.assertFalse(self.exists(config), config)
        self.assertIn(f'com.humanware.app.{service}', self.read(policy))
        self.assertEqual((self.root / policy).stat().st_mode & 0o777, 0o644)
        for menu in ('mnt/profile/appmenu.xml', 'mnt/profile/userprofile/appmenu.xml'):
            if self.exists(menu):
                self.assertNotIn(f'"{app_id}"', self.read(menu), menu)
        self.assertTrue(self.exists(f'{STATE}/apps/{service}/installed'))
        self.assertFalse(self.exists(f'{STATE}/apps/{service}/row'))


class Install(SyncBase):
    @each_shell
    def test_fresh_install_writes_everything_in_registry_order(self):
        self.conf('package-manager.conf', PM)
        self.conf('braille-shell.conf', BS)
        self.sync()
        self.assert_installed('package_manager', PM_ROW)
        self.assert_installed('braille_shell', BS_ROW)
        self.assertEqual(self.read('usr/bin/bread-braille-shell'),
                         '#!/bin/sh\nexport BREAD_ACTIVITY=1004\nexport BREAD_SERVICE=com.humanware.app.braille_shell\n'
                         "export BREAD_APP_NAME='braille shell'\n"
                         'exec /opt/bin/bread-app-run /opt/lib/braille-shell/braille-shell --daemon\n')
        self.assertEqual(self.read('mnt/profile/appsConfigs/braille_shell.xml'),
                         '<version>0.60</version>\n<app id="org.librebraille.BrailleShell"><type>app</type>'
                         '<exec>bread-braille-shell</exec></app>\n')
        # Sorted conf names: braille-shell.conf before package-manager.conf, both before the clock.
        lines = self.read('mnt/profile/appmenu.xml').splitlines()
        self.assertLess(lines.index(BS_ROW), lines.index(PM_ROW))
        self.assertEqual(lines[lines.index(PM_ROW) + 1], '<app id="com.humanware.clock"/>')
        self.assertEqual(self.read('mnt/profile/userprofile/appmenu.xml'), self.read('mnt/profile/appmenu.xml'))
        self.assertEqual((self.root / STATE).stat().st_mode & 0o777, 0o700)
        self.assertIn('result 0 ok', self.status())
        self.assertIn('app braille_shell installed', self.status())
        self.assertIn('ReloadConfig', self.reload_log.read_text())
        self.assertEqual(self.read(f'{STATE}/env'), 'runtime=commercial-2.6\nmodel=_APHQT40\nmenu_version=0.60\n')
        self.assertFalse(self.exists(f'{STATE}/journal'))
        self.assertFalse(self.exists(f'{STATE}/lock'))

    @each_shell
    def test_second_run_writes_nothing(self):
        self.conf('package-manager.conf', PM)
        self.conf('braille-shell.conf', BS)
        self.sync()
        self.reload_log.unlink()
        before = self.snapshot()
        self.sync()
        self.assertEqual(self.snapshot(), before)
        self.assertFalse(self.reload_log.exists())
        self.assertIn('app braille_shell ok', self.status())

    @each_shell
    def test_nothing_to_manage_is_a_quiet_no_op(self):
        before = self.snapshot()
        (self.root / 'etc/sw-versions').unlink()  # never consulted without managed apps
        self.sync()
        self.assertEqual(self.status(), 'result 0 ok\n')
        self.assertEqual({k for k in self.snapshot() if not k.startswith(STATE)}, set(before) - {'etc/sw-versions'})

    @each_shell
    def test_changed_conf_rewrites_unchanged_files_and_row(self):
        self.conf('braille-shell.conf', BS)
        self.sync()
        self.conf('braille-shell.conf', BS.replace('menu=braille shell', 'menu=shell')
                  .replace('--daemon', '--daemon --verbose'))
        self.sync()
        self.assertIn('--verbose', self.read('usr/bin/bread-braille-shell'))
        row = BS_ROW.replace('name="braille shell" locName="braille shell"', 'name="shell" locName="shell"')
        for menu in ('mnt/profile/appmenu.xml', 'mnt/profile/userprofile/appmenu.xml'):
            self.assertIn(row, self.read(menu).splitlines())
            self.assertNotIn(BS_ROW, self.read(menu).splitlines())
        self.assertIn('app braille_shell updated', self.status())

    @each_shell
    def test_an_older_app_id_keeps_working_until_its_package_renames_it(self):
        self.conf('package-manager.conf', PM)
        self.conf('braille-shell.conf', BS2)
        self.sync()
        # What bread-menuext 0.2-3 generated and recorded for the old name.
        for path in [*(self.root / 'mnt/profile').rglob('*.xml'), *(self.root / STATE / 'apps').rglob('*'),
                     self.root / APPS_D / 'braille-shell.conf']:
            if path.is_file():
                path.write_text(path.read_text().replace(BS_APP, 'org.bread.app.2004'))
        before = self.contents()
        self.sync()
        self.assertIn('app braille_shell ok', self.status())
        self.assertEqual(self.contents(), before)
        # The package ships its own name: the rows and configuration it owns follow.
        self.conf('braille-shell.conf', BS)
        self.sync()
        self.assert_installed('braille_shell', BS_ROW)
        self.assert_installed('package_manager', PM_ROW)
        for menu in ('mnt/profile/appmenu.xml', 'mnt/profile/userprofile/appmenu.xml'):
            self.assertNotIn('org.bread.', self.read(menu), menu)
        self.assertEqual(self.read('mnt/profile/appsConfigs/braille_shell.xml'),
                         '<version>0.60</version>\n<app id="org.librebraille.BrailleShell"><type>app</type>'
                         '<exec>bread-braille-shell</exec></app>\n')
        self.assertIn('app braille_shell updated', self.status())
        snapshot = self.snapshot()
        self.sync()
        self.assertEqual(self.snapshot(), snapshot)

    @each_shell
    def test_reflashed_files_are_recreated(self):
        self.conf('braille-shell.conf', BS)
        self.sync()
        for relative in GENERATED['braille_shell']:
            (self.root / relative).unlink()
        for menu in ('appmenu.xml', 'userprofile/appmenu.xml'):
            (self.root / 'mnt/profile' / menu).write_text(MENU)
        self.sync()
        self.assert_installed('braille_shell', BS_ROW)


class Removal(SyncBase):
    @each_shell
    def test_deleting_the_conf_removes_everything(self):
        self.conf('braille-shell.conf', BS)
        self.conf('package-manager.conf', PM)
        self.sync()
        (self.root / APPS_D / 'braille-shell.conf').unlink()
        self.sync()
        self.assert_absent('braille_shell')
        self.assert_installed('package_manager', PM_ROW)
        self.assertIn('app braille_shell removed', self.status())
        (self.root / APPS_D / 'package-manager.conf').unlink()
        self.sync()
        self.assert_absent('package_manager')
        for menu in ('appmenu.xml', 'userprofile/appmenu.xml'):
            self.assertEqual(self.read('mnt/profile/' + menu), MENU)
        self.assertFalse(self.exists(f'{STATE}/env'))

    @each_shell
    def test_renamed_removing_conf_is_removed(self):
        # The package prerm renames its conf to .removing before syncing.
        path = self.conf('braille-shell.conf', BS)
        self.sync()
        path.rename(path.with_name('braille-shell.conf.removing'))
        self.sync('--require', 'braille_shell')
        self.assert_absent('braille_shell')

    @each_shell
    def test_user_edits_are_preserved(self):
        self.conf('braille-shell.conf', BS)
        self.sync()
        launcher = self.root / 'usr/bin/bread-braille-shell'
        launcher.write_text('#!/bin/sh\nexec my-own-shell\n')
        self.sync()
        self.assertEqual(launcher.read_text(), '#!/bin/sh\nexec my-own-shell\n')
        self.assertIn('app braille_shell diverged', self.status())
        # A changed conf still leaves the edited file alone.
        self.conf('braille-shell.conf', BS.replace('--daemon', '--daemon --x'))
        self.sync()
        self.assertEqual(launcher.read_text(), '#!/bin/sh\nexec my-own-shell\n')
        self.assertIn('app braille_shell diverged', self.status())
        (self.root / APPS_D / 'braille-shell.conf').unlink()
        result = self.sync()
        self.assertEqual(launcher.read_text(), '#!/bin/sh\nexec my-own-shell\n')
        self.assertIn('preserving changed file', result.stderr)
        self.assertFalse(self.exists('mnt/profile/appsConfigs/braille_shell.xml'))
        self.assertNotIn(BS_APP, self.read('mnt/profile/appmenu.xml'))

    @each_shell
    def test_an_invalid_conf_keeps_its_files(self):
        self.conf('braille-shell.conf', BS)
        self.sync()
        before = self.contents()
        self.conf('braille-shell.conf', BS + 'color=blue\n')
        self.sync(expect=4)
        after = self.contents()
        del after[APPS_D + '/braille-shell.conf'], before[APPS_D + '/braille-shell.conf']
        self.assertEqual(after, before)
        self.assertIn('app braille_shell kept invalid conf: unknown key color', self.status())
        # Without menu= the conf is valid but no longer asks for the app.
        self.conf('braille-shell.conf', BS.replace('menu=braille shell\nservice=braille_shell\n', ''))
        self.sync()
        self.assert_absent('braille_shell')

    @each_shell
    def test_unmanaged_and_system_confs_are_untouched(self):
        fmarg = 'id=2010\napp_id=org.example.fmarg\nname=fmarg\nexec=/opt/bin/fmarg\nextensions=.txt\n'
        self.conf('fmarg.conf', fmarg)
        self.conf('development-tools.conf', 'id=1000\napp_id=org.librebraille.DevelopmentTools\nname=development tools\n'
                  'exec=/opt/bin/bread-app-run /usr/sbin/development-tools --daemon\n', 'etc/bread-menu/apps.d')
        before = self.contents()
        self.sync()
        self.assertEqual({k: v for k, v in self.contents().items() if not k.startswith(STATE)}, before)
        # A system conf asking for generation is reported, never acted on.
        self.conf('system.conf', BS.replace('1004', '2020').replace('braille_shell', 'system_app'),
                  'etc/bread-menu/apps.d')
        self.sync(expect=4)
        self.assertIn('conf system.conf skipped', self.status())
        self.assertFalse(self.exists('usr/bin/bread-system-app'))


class Conflicts(SyncBase):
    @each_shell
    def test_clash_with_the_system_registry_adds_nothing_but_still_removes(self):
        self.conf('package-manager.conf', PM)
        self.sync()
        self.conf('braille-shell.conf', BS2)
        system = self.conf('other.conf', 'id=2004\napp_id=org.example.other\nname=other\nexec=/bin/other\n',
                           'etc/bread-menu/apps.d')
        self.sync(expect=4)
        self.assertIn('registry clash', self.status())
        self.assertFalse(self.exists('usr/bin/bread-braille-shell'))
        self.assert_installed('package_manager', PM_ROW)
        (self.root / APPS_D / 'package-manager.conf').unlink()
        self.sync(expect=4)
        self.assert_absent('package_manager')
        system.unlink()
        self.sync()
        self.assert_installed('braille_shell', BS_ROW)

    @each_shell
    def test_occupied_files_and_rows_are_per_app_conflicts(self):
        self.conf('braille-shell.conf', BS)
        self.conf('package-manager.conf', PM)
        occupied = self.root / 'usr/bin/bread-braille-shell'
        occupied.write_text('someone else\n')
        self.sync(expect=4)
        self.assertEqual(occupied.read_text(), 'someone else\n')
        self.assertIn('app braille_shell conflict occupied /usr/bin/bread-braille-shell', self.status())
        self.assertNotIn(BS_APP, self.read('mnt/profile/appmenu.xml'))
        self.assertFalse(self.exists('mnt/profile/appsConfigs/braille_shell.xml'))
        self.assert_installed('package_manager', PM_ROW)
        result = self.sync('--require', 'braille_shell', expect=5)
        self.assertEqual(result.returncode, 5)
        self.sync('--require', 'package_manager')
        occupied.unlink()
        self.sync()
        self.assert_installed('braille_shell', BS_ROW)

    @each_shell
    def test_a_different_untracked_row_is_a_conflict_and_an_exact_one_is_adopted(self):
        self.conf('braille-shell.conf', BS)
        different = BS_ROW.replace('active="true"', 'active="false"')
        menu = MENU.replace('<app id="com.humanware.clock"/>', different + '\n<app id="com.humanware.clock"/>')
        (self.root / 'mnt/profile/appmenu.xml').write_text(menu)
        self.sync(expect=4)
        self.assertIn('menu row for org.librebraille.BrailleShell is occupied', self.status())
        self.assertFalse(self.exists('usr/bin/bread-braille-shell'))
        exact = MENU.replace('<app id="com.humanware.clock"/>', BS_ROW + '\n<app id="com.humanware.clock"/>')
        (self.root / 'mnt/profile/appmenu.xml').write_text(exact)
        self.sync()
        self.assertEqual(self.read('mnt/profile/appmenu.xml'), exact)
        self.assert_installed('braille_shell', BS_ROW)

    @each_shell
    def test_an_unsupported_menu_is_a_conflict(self):
        self.conf('braille-shell.conf', BS)
        (self.root / 'mnt/profile/userprofile/appmenu.xml').write_text(MENU.replace('0.60', '0.61'))
        self.sync(expect=4)
        self.assertIn('unsupported menu', self.status())
        self.assertEqual(self.read('mnt/profile/appmenu.xml'), MENU)

    @each_shell
    def test_rows_are_removed_only_as_single_elements(self):
        self.conf('braille-shell.conf', BS)
        self.sync()
        menu = self.root / 'mnt/profile/appmenu.xml'
        shared = menu.read_text().replace(BS_ROW + '\n<app id="com.humanware.clock"/>',
                                          BS_ROW + '<app id="com.humanware.clock"/>')
        menu.write_text(shared)
        before = self.contents()
        (self.root / APPS_D / 'braille-shell.conf').rename(self.root / APPS_D / 'braille-shell.conf.removing')
        self.sync(expect=4)
        self.assertIn('app braille_shell conflict menu line for org.librebraille.BrailleShell is not a single', self.status())
        after = self.contents()
        del before[APPS_D + '/braille-shell.conf'], after[APPS_D + '/braille-shell.conf.removing']
        self.assertEqual(after, before)
        self.sync('--require', 'braille_shell', expect=5)
        # A trailing comment still makes a single element.
        menu.write_text(MENU.replace('<app id="com.humanware.clock"/>',
                                     BS_ROW + ' <!-- mine -->\n<app id="com.humanware.clock"/>'))
        self.sync('--require', 'braille_shell')
        self.assertEqual(menu.read_text(), MENU)
        self.assert_absent('braille_shell')

    EDITORS = ('<version>0.60</version>\n<appmenu>\n<product id="_APHBT20">\n<app id="com.humanware.clock"/>\n'
               '</product>\n<product id="_APHQT40">\n'
               '<app id="org.librebraille.DevelopmentTools" xml="development_tools.xml" name="development tools" '
               'locName="development tools" active="true" optional="true" switchToOnBoot="false" bootFlags="3"/>\n'
               '<app id="org.bread.menutest.1002" xml="keypad.xml" name="keypad"/> <!-- nls-editor:Keypad -->\n'
               '<app id="org.bread.menutest.1003" xml="keybrf.xml" name="keybrf"/><!--nls-editor:Keybrf-->\n'
               '<app id="com.humanware.clock"/>\n</product>\n</appmenu>\n')

    @each_shell
    def test_other_extension_rows_survive_install_and_removal(self):
        for name in ('appmenu.xml', 'userprofile/appmenu.xml'):
            (self.root / 'mnt/profile' / name).write_text(self.EDITORS)
        self.conf('development-tools.conf', 'id=1000\napp_id=org.librebraille.DevelopmentTools\nname=development tools\n'
                  'exec=/opt/bin/bread-app-run /usr/sbin/development-tools --daemon\n', 'etc/bread-menu/apps.d')
        self.conf('nls-keypad.conf', 'id=1002\napp_id=org.bread.menutest.1002\nname=Keypad\nexec=/opt/bin/Keypad\n')
        self.conf('nls-keybrf.conf', 'id=1003\napp_id=org.bread.menutest.1003\nname=Keybrf\nexec=/opt/bin/Keybrf\n')
        self.conf('braille-shell.conf', BS)
        self.conf('package-manager.conf', PM)
        self.sync()
        lines = self.read('mnt/profile/appmenu.xml').splitlines()
        self.assertEqual(lines[-5:-3], [BS_ROW, PM_ROW])
        for name in ('braille-shell.conf', 'package-manager.conf'):
            (self.root / APPS_D / name).unlink()
        self.sync()
        for name in ('appmenu.xml', 'userprofile/appmenu.xml'):
            self.assertEqual(self.read('mnt/profile/' + name), self.EDITORS, name)

    @each_shell
    def test_duplicate_service_keeps_the_first(self):
        self.conf('a.conf', BS)
        self.conf('b.conf', BS.replace('1004', '2005').replace(BS_APP, BS_APP + '_b').replace('braille shell\n', 'second\n'))
        self.sync(expect=4)
        self.assertIn('conf b.conf skipped duplicate service braille_shell', self.status())
        self.assertNotIn(BS_APP + '_b', self.read('mnt/profile/appmenu.xml'))
        self.assert_installed('braille_shell', BS_ROW)
        # The tracked conf keeps its service even when a new one sorts first.
        self.conf('0.conf', BS.replace('1004', '2006').replace(BS_APP, BS_APP + '_0'))
        self.sync(expect=4)
        self.assertIn('conf 0.conf skipped duplicate service braille_shell', self.status())
        self.assertIn(BS_ROW, self.read('mnt/profile/appmenu.xml'))

    @each_shell
    def test_app_id_rule(self):
        for text, verdict in (
                (BS, 'ok'),
                (BS.replace('id=1004\n', ''), 'ok'),
                (BS2.replace(BS_APP, 'org.bread.app.1004'), 'ok'),
                (BS2.replace(BS_APP, 'org.bread.menutest.1002'), 'ok'),
                (BS2.replace(BS_APP, 'Org.Example_2.App'), 'ok'),
                (BS2.replace(BS_APP, 'shell'), 'ok'),
                (BS2.replace(BS_APP, 'org.libre-braille.shell'), 'ok'),
                (BS2.replace(BS_APP, 'org.libre braille'), 'reject: bad app_id'),
                (BS2.replace(BS_APP, 'org/librebraille'), 'reject: bad app_id'),
                (BS2.replace(BS_APP, 'com.humanware.shell'), 'reject: bad app_id'),
                (BS2.replace(BS_APP, 'c' * 96), 'ok'),
                (BS2.replace(BS_APP, 'c' * 97), 'reject: bad app_id'),
                # 1000-1999: only the system applications' own entries.
                (BS.replace(BS_APP, 'org.example.shell'), 'reject: id 1004 is reserved for ' + BS_APP),
                (PM.replace(PM_APP, 'org.example.pm'), 'reject: id 1001 is reserved for ' + PM_APP),
                ('id=1002\napp_id=org.bread.menutest.1002\nname=k\nexec=/opt/bin/k\n', 'ok'),
                ('id=1003\napp_id=org.bread.menutest.1002\nname=k\nexec=/opt/bin/k\n',
                 'reject: id 1003 is reserved for org.bread.menutest.1003'),
                (BS.replace('id=1004', 'id=1500').replace(BS_APP, 'org.example.shell'), 'reject: ids 1000-1999 are reserved for system apps'),
                (BS.replace('id=1004', 'id=01999'), 'reject: ids 1000-1999 are reserved for system apps'),
                (BS.replace('id=1004', 'id=999').replace(BS_APP, 'org.example.shell'), 'ok'),
                (BS.replace('id=1004', 'id=99'), 'reject: id must be 100..65535'),
                (BS.replace('id=1004', 'id='), 'reject: id must be 100..65535')):
            path = self.conf('probe.conf', text)
            result = self.run_menu('check', str(path), root=False)
            self.assertEqual(result.stdout.strip(), verdict, text)
            self.assertEqual(result.returncode, 0 if verdict == 'ok' else 1)
        path.unlink()
        self.conf('braille-shell.conf', BS.replace(BS_APP, 'com.humanware.shell'))
        self.sync(expect=4)
        self.assertIn('conf braille-shell.conf invalid bad app_id', self.status())
        self.assertFalse(self.exists('usr/bin/bread-braille-shell'))

    @each_shell
    def test_cellshock_apps_keep_their_rows_when_their_old_app_ids_are_renamed(self):
        tools = ('id=1000\napp_id=org.librebraille.DevelopmentTools\nname=development tools\n'
                 'exec=/opt/bin/bread-app-run /usr/sbin/development-tools --daemon\n')
        keypad = 'id=1002\napp_id=org.bread.menutest.1002\nname=Keypad\nexec=/opt/bin/Keypad\n'
        # Recovery writes the Development Tools row itself, between its markers.
        marked = ('<!-- ssh-unlock-development-tools -->\n'
                  '<app id="org.bread.menutest.1000" xml="development_tools.xml" name="development tools"/>\n'
                  '<!-- /ssh-unlock-development-tools -->\n')
        for menu in ('mnt/profile/appmenu.xml', 'mnt/profile/userprofile/appmenu.xml'):
            (self.root / menu).write_text(MENU.replace('<app id="com.humanware.clock"/>', marked + '<app id="com.humanware.clock"/>'))
        self.conf('package-manager.conf', PM)
        self.conf('braille-shell.conf', BS)
        self.conf('development-tools.conf', tools, 'etc/bread-menu/apps.d')
        self.conf('keypad.conf', keypad)
        self.sync()
        installed = self.contents()
        # What bread-menuext 0.2 generated and recorded under the old names.
        old = {PM_APP: 'org.bread.menutest.1001', BS_APP: 'org.bread.app.1004', 'org.librebraille.DevelopmentTools': 'org.bread.menutest.1000'}
        for path in [*(self.root / 'mnt/profile').rglob('*.xml'), *(self.root / STATE / 'apps').rglob('*'),
                     *(self.root / APPS_D).glob('*.conf'), self.root / 'etc/bread-menu/apps.d/development-tools.conf']:
            if path.is_file():
                text = path.read_text()
                for new, name in old.items():
                    text = text.replace(new, name)
                path.write_text(text)
        self.sync()
        expected = {name: (data.replace(b'org.bread.menutest.1000', b'org.librebraille.DevelopmentTools'), mode)
                    for name, (data, mode) in installed.items()}
        self.assertEqual(self.contents(), expected)
        self.assertIn('<app id="org.librebraille.DevelopmentTools" xml="development_tools.xml"', self.read('mnt/profile/appmenu.xml'))
        self.assertIn('renamed app_id /' + APPS_D + '/braille-shell.conf', self.status())
        self.assertEqual(self.read(APPS_D + '/keypad.conf'), keypad)
        for name, verdict in (('braille-shell.conf', 'ok'), ('package-manager.conf', 'ok'), ('keypad.conf', 'ok')):
            self.assertEqual(self.run_menu('check', str(self.root / APPS_D / name), root=False).stdout.strip(), verdict)
        snapshot = self.snapshot()
        self.sync()
        self.assertEqual(self.snapshot(), snapshot)

    @each_shell
    def test_a_changed_app_id_replaces_the_row_and_configuration(self):
        self.conf('package-manager.conf', PM)
        self.conf('braille-shell.conf', BS2)
        self.sync()
        self.conf('braille-shell.conf', BS2.replace(BS_APP, 'org.example.shell'))
        self.sync()
        self.assert_installed('braille_shell', BS_ROW.replace(BS_APP, 'org.example.shell'))
        self.assert_installed('package_manager', PM_ROW)
        for menu in ('mnt/profile/appmenu.xml', 'mnt/profile/userprofile/appmenu.xml'):
            self.assertNotIn(BS_APP, self.read(menu), menu)
        self.assertIn('<app id="org.example.shell">', self.read('mnt/profile/appsConfigs/braille_shell.xml'))
        snapshot = self.snapshot()
        self.sync()
        self.assertEqual(self.snapshot(), snapshot)


class UserMenu(SyncBase):
    def assert_synthesized_user_menu_cleaned_up(self, first, second):
        user = self.root / 'mnt/profile/userprofile/appmenu.xml'
        user.unlink()
        self.conf('package-manager.conf', PM)
        self.conf('braille-shell.conf', BS)
        self.sync()
        self.assertTrue(self.exists(f'{STATE}/menus/synthesized'))
        self.assertEqual(user.read_text(), self.read('mnt/profile/appmenu.xml'))
        (self.root / APPS_D / first).unlink()
        self.sync()
        self.assertTrue(user.exists(), 'the remaining app keeps the synthesized menu')
        self.sync()
        (self.root / APPS_D / second).unlink()
        self.sync()
        self.assertFalse(user.exists())
        self.assertEqual(self.read('mnt/profile/appmenu.xml'), MENU)
        self.assertFalse(self.exists(f'{STATE}/menus/synthesized'))

    @each_shell
    def test_synthesized_user_menu_is_removed_with_package_manager_first(self):
        self.assert_synthesized_user_menu_cleaned_up('package-manager.conf', 'braille-shell.conf')

    @each_shell
    def test_synthesized_user_menu_is_removed_with_braille_shell_first(self):
        self.assert_synthesized_user_menu_cleaned_up('braille-shell.conf', 'package-manager.conf')

    @each_shell
    def test_an_edited_synthesized_user_menu_stays(self):
        user = self.root / 'mnt/profile/userprofile/appmenu.xml'
        user.unlink()
        self.conf('braille-shell.conf', BS)
        self.sync()
        user.write_text(user.read_text().replace('<app id="com.humanware.clock"/>',
                                                 '<app id="com.humanware.notes"/>\n<app id="com.humanware.clock"/>'))
        (self.root / APPS_D / 'braille-shell.conf').unlink()
        self.sync()
        self.assertIn('com.humanware.notes', user.read_text())
        self.assertNotIn(BS_APP, user.read_text())

    @each_shell
    def test_a_service_only_app_never_synthesizes_the_user_menu(self):
        user = self.root / 'mnt/profile/userprofile/appmenu.xml'
        user.unlink()
        self.conf('braille-shell.conf', BS_SERVICE)
        self.sync()
        self.assert_policy_only()
        self.assertFalse(user.exists())
        self.assertFalse(self.exists(f'{STATE}/menus/synthesized'))
        self.assertEqual(self.read('mnt/profile/appmenu.xml'), MENU)

    @each_shell
    def test_dropping_the_last_row_removes_the_synthesized_user_menu(self):
        user = self.root / 'mnt/profile/userprofile/appmenu.xml'
        user.unlink()
        self.conf('package-manager.conf', PM)
        self.conf('braille-shell.conf', BS)
        self.sync()
        self.assertTrue(self.exists(f'{STATE}/menus/synthesized'))
        self.conf('braille-shell.conf', BS_SERVICE)
        self.sync()
        self.assert_policy_only()
        self.assertTrue(user.exists(), 'Package Manager still has a row')
        self.assertEqual(user.read_text(), self.read('mnt/profile/appmenu.xml'))
        self.assertTrue(self.exists(f'{STATE}/menus/synthesized'))
        (self.root / APPS_D / 'package-manager.conf').unlink()
        self.sync()
        self.assertFalse(user.exists())
        self.assertFalse(self.exists(f'{STATE}/menus/synthesized'))
        self.assertEqual(self.read('mnt/profile/appmenu.xml'), MENU)
        self.assert_policy_only()
        # Alone, the transition itself takes the synthesized menu out too.
        self.fresh()
        user = self.root / 'mnt/profile/userprofile/appmenu.xml'
        user.unlink()
        self.conf('braille-shell.conf', BS)
        self.sync()
        self.conf('braille-shell.conf', BS_SERVICE)
        self.sync()
        self.assertFalse(user.exists())
        self.assertFalse(self.exists(f'{STATE}/menus/synthesized'))
        self.assert_policy_only()


class ServiceOnly(SyncBase):
    """service= without menu=: bread-menu manages only the D-Bus policy."""

    @each_shell
    def test_fresh_install_writes_only_the_policy(self):
        self.conf('package-manager.conf', PM)
        self.conf('braille-shell.conf', BS_SERVICE)
        self.sync('--require', 'braille_shell')
        self.assert_policy_only()
        self.assertEqual(self.read('etc/dbus-1/system.d/braille-shell.conf'), BS_POLICY)
        self.assert_installed('package_manager', PM_ROW)
        self.assertEqual(self.read(f'{STATE}/apps/braille_shell/files'), '\n\netc/dbus-1/system.d/braille-shell.conf\n')
        self.assertIn('app braille_shell installed', self.status())
        self.assertIn('ReloadConfig', self.reload_log.read_text())
        self.reload_log.unlink()
        before = self.snapshot()
        self.sync('--require', 'braille_shell')
        self.assertEqual(self.snapshot(), before)
        self.assertIn('app braille_shell ok', self.status())
        status = self.run_menu('status')
        self.assertIn('tracked braille_shell activity=1004 conf=braille-shell.conf', status.stdout)

    @each_shell
    def test_removal_takes_only_the_policy_and_leaves_the_menus(self):
        self.conf('package-manager.conf', PM)
        self.conf('braille-shell.conf', BS_SERVICE)
        self.sync()
        menus = {name: self.read(name) for name in ('mnt/profile/appmenu.xml', 'mnt/profile/userprofile/appmenu.xml')}
        (self.root / APPS_D / 'braille-shell.conf').rename(self.root / APPS_D / 'braille-shell.conf.removing')
        self.sync('--require', 'braille_shell')
        self.assert_absent('braille_shell')
        self.assertIn('app braille_shell removed', self.status())
        self.assertEqual({name: self.read(name) for name in menus}, menus)
        self.assert_installed('package_manager', PM_ROW)
        # purge of a service-only app touches no menu either.
        self.conf('braille-shell.conf', BS_SERVICE)
        (self.root / APPS_D / 'package-manager.conf').unlink()
        self.sync()
        result = self.run_menu('purge')
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assert_absent('braille_shell')
        for name in ('appmenu.xml', 'userprofile/appmenu.xml'):
            self.assertEqual(self.read('mnt/profile/' + name), MENU)

    @each_shell
    def test_dropping_menu_removes_row_launcher_and_config_and_keeps_the_policy(self):
        self.conf('package-manager.conf', PM)
        self.conf('braille-shell.conf', BS)
        self.sync()
        policy = self.read('etc/dbus-1/system.d/braille-shell.conf')
        self.conf('braille-shell.conf', BS_SERVICE)
        self.sync('--require', 'braille_shell')
        self.assert_policy_only()
        self.assertEqual(self.read('etc/dbus-1/system.d/braille-shell.conf'), policy)
        self.assert_installed('package_manager', PM_ROW)
        for menu in ('appmenu.xml', 'userprofile/appmenu.xml'):
            self.assertEqual(self.read('mnt/profile/' + menu),
                             MENU.replace('<app id="com.humanware.clock"/>', PM_ROW + '\n<app id="com.humanware.clock"/>'))
        self.assertIn('app braille_shell updated', self.status())
        snapshot = self.snapshot()
        self.sync()
        self.assertEqual(self.snapshot(), snapshot)
        # And back: menu= brings the launcher, configuration and row again.
        self.conf('braille-shell.conf', BS)
        self.sync('--require', 'braille_shell')
        self.assert_installed('braille_shell', BS_ROW)
        self.assertIn('app braille_shell updated', self.status())
        (self.root / APPS_D / 'braille-shell.conf').unlink()
        self.sync()
        self.assert_absent('braille_shell')

    @each_shell
    def test_dropping_menu_keeps_changed_files(self):
        self.conf('braille-shell.conf', BS)
        self.sync()
        launcher = self.root / 'usr/bin/bread-braille-shell'
        launcher.write_text('#!/bin/sh\nexec my-own-shell\n')
        self.conf('braille-shell.conf', BS_SERVICE)
        result = self.sync()
        self.assertIn('preserving changed file: /usr/bin/bread-braille-shell', result.stderr)
        self.assertEqual(launcher.read_text(), '#!/bin/sh\nexec my-own-shell\n')
        self.assertFalse(self.exists('mnt/profile/appsConfigs/braille_shell.xml'))
        self.assertNotIn(BS_APP, self.read('mnt/profile/appmenu.xml'))
        self.assertIn('app braille_shell diverged', self.status())
        # The kept launcher is no longer ours: adding menu= again finds it occupied.
        self.conf('braille-shell.conf', BS)
        self.sync(expect=4)
        self.assertIn('app braille_shell conflict occupied /usr/bin/bread-braille-shell', self.status())
        self.assertEqual(launcher.read_text(), '#!/bin/sh\nexec my-own-shell\n')
        self.assertFalse(self.exists('mnt/profile/appsConfigs/braille_shell.xml'))
        self.assertNotIn(BS_APP, self.read('mnt/profile/appmenu.xml'))
        self.assertFalse(self.exists(f'{STATE}/apps/braille_shell/row'))
        launcher.unlink()
        self.sync()
        self.assert_installed('braille_shell', BS_ROW)

    @each_shell
    def test_dropping_menu_needs_a_removable_row(self):
        self.conf('braille-shell.conf', BS)
        self.sync()
        menu = self.root / 'mnt/profile/appmenu.xml'
        menu.write_text(menu.read_text().replace(BS_ROW + '\n<app id="com.humanware.clock"/>',
                                                 BS_ROW + '<app id="com.humanware.clock"/>'))
        before = self.contents()
        self.conf('braille-shell.conf', BS_SERVICE)
        self.sync(expect=4)
        self.assertIn('app braille_shell conflict menu line for org.librebraille.BrailleShell is not a single', self.status())
        after = self.contents()
        del before[APPS_D + '/braille-shell.conf'], after[APPS_D + '/braille-shell.conf']
        self.assertEqual(after, before)
        self.sync('--require', 'braille_shell', expect=5)
        menu.write_text(MENU.replace('<app id="com.humanware.clock"/>',
                                     BS_ROW + ' <!-- mine -->\n<app id="com.humanware.clock"/>'))
        self.sync('--require', 'braille_shell')
        self.assertEqual(menu.read_text(), MENU)
        self.assert_policy_only()

    @each_shell
    def test_an_untracked_policy_is_occupied_even_when_identical(self):
        # Development Tools' policy comes from recovery, byte for byte what
        # bread-menu would write for service=development_tools. It is never ours.
        tools = (FIXTURES / 'development-tools.conf').read_bytes()
        policy = self.root / 'etc/dbus-1/system.d/development-tools.conf'
        policy.parent.mkdir(parents=True)
        policy.write_bytes(tools)
        policy.chmod(0o644)
        self.conf('package-manager.conf', PM)
        self.conf('tools.conf', 'id=2100\napp_id=org.example.tools\nname=tools\n'
                  'exec=/opt/bin/bread-app-run /usr/sbin/development-tools --daemon\nservice=development_tools\n')
        before = self.snapshot()['etc/dbus-1/system.d/development-tools.conf']
        self.sync('--require', 'development_tools', expect=5)
        self.assertIn('app development_tools conflict occupied /etc/dbus-1/system.d/development-tools.conf',
                      self.status())
        self.assertFalse(self.exists(f'{STATE}/apps/development_tools'))
        (self.root / APPS_D / 'tools.conf').unlink()
        self.sync()
        self.assertEqual(self.snapshot()['etc/dbus-1/system.d/development-tools.conf'], before)
        self.conf('tools.conf', 'id=2100\napp_id=org.example.tools\nname=tools\n'
                  'exec=/opt/bin/bread-app-run /usr/sbin/development-tools --daemon\nservice=development_tools\n')
        self.sync(expect=4)
        result = self.run_menu('purge')
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(self.snapshot()['etc/dbus-1/system.d/development-tools.conf'], before)
        self.assertEqual(policy.read_bytes(), tools)
        self.assert_absent('package_manager')

    @each_shell
    def test_identical_untracked_files_of_a_menu_app_are_occupied(self):
        self.conf('braille-shell.conf', BS)
        self.sync()
        copies = {relative: self.read(relative) for relative in GENERATED['braille_shell']}
        self.fresh()
        for relative, text in copies.items():
            (self.root / relative).parent.mkdir(parents=True, exist_ok=True)
            (self.root / relative).write_text(text)
        self.conf('braille-shell.conf', BS)
        before = self.contents()
        self.sync(expect=4)
        self.assertIn('app braille_shell conflict occupied /usr/bin/bread-braille-shell', self.status())
        self.assertEqual({k: v for k, v in self.contents().items() if not k.startswith(STATE)}, before)

    @each_shell
    def test_a_service_only_app_gaining_menu_with_a_new_activity_leaves_other_rows(self):
        a = 'id=2100\napp_id=org.example.a\nname=a\nexec=/opt/bin/a\nservice=zz_a\n'
        self.conf('z-a.conf', a)
        self.sync()
        self.assertFalse(self.exists(f'{STATE}/apps/zz_a/row'))
        # A moves to 2101 with a row; B takes 2100 and sorts first.
        self.conf('z-a.conf', a.replace('2100', '2101') + 'menu=a\n')
        self.conf('a-b.conf', 'id=2100\napp_id=org.example.b\nname=b\nexec=/opt/bin/b\nmenu=b\nservice=aa_b\n')
        self.sync()
        for menu in ('mnt/profile/appmenu.xml', 'mnt/profile/userprofile/appmenu.xml'):
            text = self.read(menu)
            self.assertEqual(text.count('id="org.example.a"'), 1, menu)
            self.assertEqual(text.count('id="org.example.b"'), 1, menu)
        self.assertEqual(self.read(f'{STATE}/apps/zz_a/activity'), '2101\n')
        self.assertIn('app aa_b installed', self.status())
        self.assertIn('app zz_a updated', self.status())

    @each_shell
    def test_the_managed_rules_apply_without_menu(self):
        for text, verdict in (
                (BS_SERVICE, 'ok'),
                (BS_SERVICE.replace(BS_APP, 'com.humanware.x'), 'reject: bad app_id'),
                (BS_SERVICE.replace('service=braille_shell', 'service='), 'reject: bad service'),
                (BS_SERVICE.replace('service=braille_shell', 'service=Braille'), 'reject: bad service')):
            path = self.conf('probe.conf', text)
            result = self.run_menu('check', str(path), root=False)
            self.assertEqual(result.stdout.strip(), verdict, text)
        path.unlink()
        # An invalid service-only conf is reported, like any managed conf.
        self.conf('braille-shell.conf', BS_SERVICE.replace('service=braille_shell', 'service=Braille'))
        self.sync(expect=4)
        self.assertIn('conf braille-shell.conf invalid bad service', self.status())
        # Only /opt/etc/bread-menu/apps.d may ask for generation.
        (self.root / APPS_D / 'braille-shell.conf').unlink()
        self.conf('system.conf', BS_SERVICE.replace('1004', '2020').replace('braille_shell', 'system_app'),
                  'etc/bread-menu/apps.d')
        self.sync(expect=4)
        self.assertIn('conf system.conf skipped', self.status())
        self.assertFalse(self.exists('etc/dbus-1/system.d/system-app.conf'))
        self.sync('--require', 'system_app', expect=5)
        # A service is unique whether or not its conf has a menu entry.
        (self.root / 'etc/bread-menu/apps.d/system.conf').unlink()
        self.conf('a.conf', BS)
        self.conf('b.conf', BS_SERVICE.replace('1004', '2005').replace(BS_APP, BS_APP + '_b'))
        self.sync(expect=4)
        self.assertIn('conf b.conf skipped duplicate service braille_shell', self.status())
        self.assert_installed('braille_shell', BS_ROW)


# A menu with the stock "online services" folder.
ONLINE = 'Mess_AppOnlineServiceMenu'
FOLDER_MENU = ('<version>0.60</version>\n<appmenu>\n<product id="_APHQT40">\n'
               '<app id="com.humanware.clock"/>\n'
               f'<menu menuName="{ONLINE}">\n<app id="com.humanware.bookshare"/>\n</menu>\n'
               '<app id="com.humanware.user_guide"/>\n</product>\n</appmenu>\n')
TOOLS = '<menu menuName="tools"><!-- bread-menu -->'


class Groups(SyncBase):
    def menus(self):
        return [self.read(m) for m in ('mnt/profile/appmenu.xml', 'mnt/profile/userprofile/appmenu.xml')]

    @each_shell
    def test_a_stock_group_puts_the_row_at_the_end_of_that_folder(self):
        self.fresh(menu=FOLDER_MENU)
        self.conf('package-manager.conf', PM + f'group={ONLINE}\n')
        self.sync()
        for menu in self.menus():
            lines = menu.splitlines()
            folder = lines.index(f'<menu menuName="{ONLINE}">')
            self.assertEqual(lines[folder + 1:folder + 4], ['<app id="com.humanware.bookshare"/>', PM_ROW, '</menu>'])
            self.assertEqual(lines.count(PM_ROW), 1)
        self.assertIn('app package_manager installed', self.status())

    @each_shell
    def test_a_new_group_makes_one_marked_folder_its_apps_share(self):
        self.conf('package-manager.conf', PM + 'group=tools\n')
        self.conf('braille-shell.conf', BS + 'group=tools\n')
        self.sync()
        for menu in self.menus():
            lines = menu.splitlines()
            self.assertEqual(lines.count(TOOLS), 1)
            folder = lines.index(TOOLS)
            self.assertEqual(set(lines[folder + 1:folder + 3]), {PM_ROW, BS_ROW})
            self.assertEqual(lines[folder + 3], '</menu>')
            self.assertEqual(lines[folder + 4], '<app id="com.humanware.clock"/>')
        before = self.snapshot()
        self.sync()
        self.assertEqual(self.snapshot(), before, 'a second sync writes nothing')

    @each_shell
    def test_a_stock_group_this_model_lacks_puts_the_row_in_the_main_list(self):
        self.conf('package-manager.conf', PM + f'group={ONLINE}\n')
        self.sync()
        for menu in self.menus():
            lines = menu.splitlines()
            self.assertNotIn('<menu', menu)
            self.assertEqual(lines[lines.index(PM_ROW) + 1], '<app id="com.humanware.clock"/>')
        before = self.snapshot()
        self.sync()
        self.assertEqual(self.snapshot(), before)

    @each_shell
    def test_changing_the_group_moves_the_row_and_drops_the_empty_folder(self):
        self.fresh(menu=FOLDER_MENU)
        self.conf('package-manager.conf', PM + 'group=tools\n')
        self.sync()
        self.conf('package-manager.conf', PM + f'group={ONLINE}\n')
        self.sync()
        for menu in self.menus():
            lines = menu.splitlines()
            self.assertNotIn(TOOLS, lines)
            self.assertEqual(lines.count(PM_ROW), 1)
            self.assertEqual(lines[lines.index(PM_ROW) + 1], '</menu>')
        self.conf('package-manager.conf', PM)
        self.sync()
        for menu in self.menus():
            lines = menu.splitlines()
            self.assertEqual(lines[lines.index(PM_ROW) + 1], '<app id="com.humanware.clock"/>')
            self.assertIn('<menu menuName="Mess_AppOnlineServiceMenu">\n<app id="com.humanware.bookshare"/>\n</menu>',
                          menu, 'the stock folder stays even when empty of our rows')

    @each_shell
    def test_removing_the_last_app_of_a_new_group_removes_its_folder(self):
        self.conf('package-manager.conf', PM + 'group=tools\n')
        self.conf('braille-shell.conf', BS + 'group=tools\n')
        self.sync()
        (self.root / APPS_D / 'braille-shell.conf').unlink()
        self.sync()
        for menu in self.menus():
            self.assertIn(f'{TOOLS}\n{PM_ROW}\n</menu>\n', menu)
        (self.root / APPS_D / 'package-manager.conf').unlink()
        self.sync()
        self.assertEqual(self.read('mnt/profile/appmenu.xml'), MENU)

    @each_shell
    def test_a_folder_the_user_added_rows_to_stays(self):
        self.conf('package-manager.conf', PM + 'group=tools\n')
        self.sync()
        for name in ('mnt/profile/appmenu.xml', 'mnt/profile/userprofile/appmenu.xml'):
            text = self.read(name).replace(f'{TOOLS}\n', f'{TOOLS}\n<app id="com.example.mine"/>\n')
            (self.root / name).write_text(text)
        (self.root / APPS_D / 'package-manager.conf').unlink()
        self.sync()
        for menu in self.menus():
            self.assertIn(f'{TOOLS}\n<app id="com.example.mine"/>\n</menu>\n', menu)

    @each_shell
    def test_group_needs_menu_and_a_label(self):
        for extra, why in (('group=tools\n', 'group without menu'), ('group=a<b\n', 'bad group')):
            with self.subTest(why=why):
                text = BS_SERVICE + extra if why == 'group without menu' else PM + extra
                path = self.conf('entry.conf', text)
                result = self.run_menu('check', str(path), root=False)
                self.assertNotEqual(result.returncode, 0)
                self.assertIn(why, result.stdout + result.stderr)


class GroupEdges(SyncBase):
    def menus(self):
        return [self.read(m) for m in ('mnt/profile/appmenu.xml', 'mnt/profile/userprofile/appmenu.xml')]

    def write_menus(self, text):
        for name in ('mnt/profile/appmenu.xml', 'mnt/profile/userprofile/appmenu.xml'):
            (self.root / name).write_text(text)

    @each_shell
    def test_stock_folder_lines_with_attributes_or_comments_are_accepted(self):
        self.fresh(menu=('<version>0.60</version>\n<appmenu>\n<product id="_APHQT40">\n'
                         '<app id="com.humanware.clock"/>\n'
                         '<menu menuName="Mess_X" icon="a"> <!-- stock -->\n<app id="com.humanware.b"/>\n</menu>\n'
                         '</product>\n</appmenu>\n'))
        self.conf('package-manager.conf', PM)
        self.conf('braille-shell.conf', BS + 'group=Mess_X\n')
        self.sync()
        for menu in self.menus():
            lines = menu.splitlines()
            self.assertEqual(lines[lines.index(PM_ROW) + 1], '<app id="com.humanware.clock"/>')
            self.assertEqual(lines[lines.index(BS_ROW) + 1], '</menu>')

    @each_shell
    def test_a_clock_inside_a_folder_is_the_main_list_and_gets_no_nested_folder(self):
        self.fresh(menu=('<version>0.60</version>\n<appmenu>\n<product id="_APHQT40">\n'
                         '<menu menuName="Mess_Main">\n<app id="com.humanware.clock"/>\n</menu>\n'
                         '</product>\n</appmenu>\n'))
        self.conf('package-manager.conf', PM)
        self.conf('braille-shell.conf', BS + 'group=tools\n')
        self.sync()
        for menu in self.menus():
            self.assertEqual(menu.count('<menu'), 1, 'no folder inside Mess_Main')
            lines = menu.splitlines()
            clock = lines.index('<app id="com.humanware.clock"/>')
            self.assertEqual(set(lines[clock - 2:clock]), {PM_ROW, BS_ROW})
            self.assertEqual(lines[clock - 3], '<menu menuName="Mess_Main">')
        before = self.snapshot()
        self.sync()
        self.assertEqual(self.snapshot(), before)
        self.assertIn('app package_manager ok', self.status())

    @each_shell
    def test_a_row_the_user_moved_stays_until_its_group_changes(self):
        self.fresh(menu=FOLDER_MENU)
        self.conf('package-manager.conf', PM)
        self.sync()
        moved = FOLDER_MENU.replace('<app id="com.humanware.bookshare"/>\n',
                                    f'<app id="com.humanware.bookshare"/>\n{PM_ROW}\n')
        self.write_menus(moved)
        self.sync()
        self.assertEqual(self.menus(), [moved, moved])
        self.assertIn('app package_manager ok', self.status())
        self.conf('package-manager.conf', PM + 'group=tools\n')
        self.sync()
        for menu in self.menus():
            self.assertIn(f'{TOOLS}\n{PM_ROW}\n</menu>\n', menu)
            self.assertEqual(menu.count(PM_ROW), 1)

    @each_shell
    def test_nested_empty_marked_folders_all_go(self):
        self.conf('package-manager.conf', PM + 'group=tools\n')
        self.sync()
        nested = self.read('mnt/profile/appmenu.xml').replace(
            f'{TOOLS}\n', '<menu menuName="outer"><!-- bread-menu -->\n' f'{TOOLS}\n').replace(
            f'{PM_ROW}\n</menu>\n', f'{PM_ROW}\n</menu>\n</menu>\n')
        self.write_menus(nested)
        (self.root / APPS_D / 'package-manager.conf').unlink()
        self.sync()
        self.assertEqual(self.menus(), [MENU, MENU])

    @each_shell
    def test_folders_of_other_models_are_left_alone(self):
        other = '<product id="_OTHER">\n<menu menuName="spare"><!-- bread-menu -->\n</menu>\n</product>\n'
        self.fresh(menu=MENU.replace('</appmenu>', other + '</appmenu>'))
        self.conf('package-manager.conf', PM + 'group=tools\n')
        self.sync()
        (self.root / APPS_D / 'package-manager.conf').unlink()
        self.sync()
        for menu in self.menus():
            self.assertIn(other, menu)
            self.assertNotIn(TOOLS, menu)


class Environments(SyncBase):
    @each_shell
    def test_nls_3_0_1(self):
        self.fresh('NLS_eReader 3.0.1_build3486', '_NLSBR20', MENU.replace('0.60', '0.44').replace('_APHQT40', '_NLSBR20'))
        self.conf('braille-shell.conf', BS)
        self.sync()
        self.assertIn('<version>0.44</version>', self.read('mnt/profile/appsConfigs/braille_shell.xml'))
        self.assert_installed('braille_shell', BS_ROW)

    @each_shell
    def test_nls_3_1_reads_the_menu_version(self):
        self.fresh('NLS_eReader 3.1.0_build4432', '_NLSBR20', MENU.replace('0.60', '0.71').replace('_APHQT40', '_NLSBR20'))
        self.conf('braille-shell.conf', BS)
        self.sync()
        self.assertIn('<version>0.71</version>', self.read('mnt/profile/appsConfigs/braille_shell.xml'))
        self.assertIn('runtime=nls-3.1\n', self.read(f'{STATE}/env'))

    @each_shell
    def test_model_falls_back_to_the_eeprom(self):
        (self.root / 'etc/ssh-unlock-model').unlink()
        self.executable('usr/sbin/readEeprom', 'echo _APHQT40')
        self.conf('braille-shell.conf', BS)
        self.sync()
        self.assert_installed('braille_shell', BS_ROW)

    @each_shell
    def test_environment_change_freezes_apps_but_not_removals(self):
        self.conf('braille-shell.conf', BS)
        self.conf('package-manager.conf', PM)
        self.sync()
        (self.root / 'etc/ssh-unlock-model').write_text('_HWQT40\n')
        self.conf('braille-shell.conf', BS.replace('--daemon', '--daemon --new'))
        before = self.snapshot()
        self.sync(expect=4)
        self.assertEqual(self.snapshot(), before)
        self.assertIn('result 4 environment-changed', self.status())
        self.assertIn('app braille_shell kept environment-changed', self.status())
        self.sync('--require', 'braille_shell', expect=5)
        # opkg remove after a reflash: the prerm's sync must still remove the app.
        (self.root / APPS_D / 'package-manager.conf').rename(self.root / APPS_D / 'package-manager.conf.removing')
        self.sync('--require', 'package_manager')
        self.assert_absent('package_manager')
        self.assertNotIn(PM_APP, self.read('mnt/profile/appmenu.xml'))
        self.assertIn(BS_ROW, self.read('mnt/profile/appmenu.xml'))
        self.assertNotIn('--new', self.read('usr/bin/bread-braille-shell'))
        self.assertEqual(self.read(f'{STATE}/env'), 'runtime=commercial-2.6\nmodel=_APHQT40\nmenu_version=0.60\n')
        # With every conf gone nothing needs the environment.
        (self.root / APPS_D / 'braille-shell.conf').unlink()
        self.sync()
        self.assert_absent('braille_shell')

    @each_shell
    def test_purge_does_not_depend_on_the_environment(self):
        self.conf('braille-shell.conf', BS)
        self.sync()
        (self.root / 'etc/sw-versions').write_text('Braille_Reader 9.9\n')
        result = self.run_menu('purge')
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assert_absent('braille_shell')

    @each_shell
    def test_a_damaged_environment_record_does_not_block_anything(self):
        self.conf('braille-shell.conf', BS)
        self.conf('package-manager.conf', PM)
        self.sync()
        env = self.root / STATE / 'env'
        for damaged in ('', 'runtime=commercial-2.6\nmod'):
            with self.subTest(damaged=damaged):
                env.write_text(damaged)
                before = {k: v for k, v in self.contents().items() if not k.startswith(STATE)}
                self.sync()
                self.assertEqual({k: v for k, v in self.contents().items() if not k.startswith(STATE)}, before)
                self.assertEqual(env.read_text(), 'runtime=commercial-2.6\nmodel=_APHQT40\nmenu_version=0.60\n')
        env.write_text('')
        (self.root / APPS_D / 'braille-shell.conf').rename(self.root / APPS_D / 'braille-shell.conf.removing')
        self.sync('--require', 'braille_shell')
        self.assert_absent('braille_shell')

    @each_shell
    def test_unsupported_firmware_changes_nothing(self):
        (self.root / 'etc/sw-versions').write_text('Braille_Reader 9.9\n')
        self.conf('braille-shell.conf', BS)
        self.sync(expect=4)
        self.assertFalse(self.exists('usr/bin/bread-braille-shell'))


class ReadOnly(SyncBase):
    def assert_read_only(self, mounts):
        self.conf('braille-shell.conf', BS)
        (self.root / 'proc/mounts').write_text(mounts)
        before = self.contents()
        self.sync(expect=3)
        self.assertEqual({k: v for k, v in self.contents().items() if not k.startswith(STATE)}, before)
        self.assertFalse(self.exists(f'{STATE}/apps'))
        self.assertIn('result 3 read-only', self.status())

    @each_shell
    def test_read_only_root(self):
        self.assert_read_only('/dev/root / ext4 ro,relatime 0 0\n')

    @each_shell
    def test_last_root_mount_decides(self):
        self.assert_read_only('rootfs / rootfs rw 0 0\n/dev/root / ext4 ro,relatime 0 0\n')
        (self.root / 'proc/mounts').write_text('rootfs / rootfs ro 0 0\n/dev/root / ext4 rw,relatime 0 0\n')
        self.sync()
        self.assert_installed('braille_shell', BS_ROW)

    @each_shell
    def test_separate_read_only_profile(self):
        self.assert_read_only('/dev/root / ext4 rw 0 0\n/dev/mmcblk0p5 /mnt/profile ext4 ro 0 0\n')

    @each_shell
    def test_environment_variable_overrides_the_mount_table(self):
        self.conf('braille-shell.conf', BS)
        fake = Path(self.work.name) / f'mounts{self.count}'
        fake.write_text('/dev/root / ext4 ro 0 0\n')
        self.sync(expect=3, env={'BREAD_MENU_MOUNTS': str(fake)})


class Transactions(SyncBase):
    @each_shell
    def test_failure_rolls_everything_back(self):
        self.conf('braille-shell.conf', BS)
        self.conf('package-manager.conf', PM)
        before = self.contents()
        for step in ('1', '4', '8'):
            result = self.sync(env={'BREAD_MENU_FAIL_AFTER': step}, expect=1)
            self.assertIn('injected failure', result.stderr)
            self.assertEqual({k: v for k, v in self.contents().items() if not k.startswith(STATE)}, before)
            self.assertFalse(self.exists(f'{STATE}/apps'))
            self.assertFalse(self.exists(f'{STATE}/journal'))
            self.assertIn('result 1 error', self.status())
            self.assertEqual(list(self.root.rglob('*.bread-menu-new')), [])
        self.sync()
        self.assert_installed('braille_shell', BS_ROW)

    @each_shell
    def test_crash_is_rolled_back_or_finished_on_the_next_run(self):
        self.conf('braille-shell.conf', BS)
        before = self.contents()
        # Five file steps (three files and two menus), then the state swap.
        for step, finished in (('2', False), ('6', True)):
            result = self.run_menu('sync', env={'BREAD_MENU_CRASH_AFTER': step})
            self.assertNotEqual(result.returncode, 0)
            self.assertTrue(self.exists(f'{STATE}/journal'))
            self.assertTrue(self.exists(f'{STATE}/lock'), 'the killed run leaves its lock behind')
            # A different boot: the lock is stale even if the PID is reused.
            (self.root / STATE / 'lock/pid').write_text('1 another-boot\n')
            self.sync()
            self.assertFalse(self.exists(f'{STATE}/journal'))
            self.assert_installed('braille_shell', BS_ROW)
            if not finished:
                (self.root / APPS_D / 'braille-shell.conf').unlink()
                self.sync()
                # Bytes only: rewritten menus are mode 600, as integrate.sh left them.
                self.assertEqual({k: v[0] for k, v in self.contents().items() if not k.startswith(STATE)},
                                 {k: v[0] for k, v in before.items() if k != APPS_D + '/braille-shell.conf'})
                self.conf('braille-shell.conf', BS)

    @each_shell
    def test_journal_rollback_restores_previous_bytes(self):
        self.conf('braille-shell.conf', BS)
        result = self.run_menu('sync', env={'BREAD_MENU_CRASH_AFTER': '3'})
        self.assertNotEqual(result.returncode, 0)
        self.assertTrue(self.exists('usr/bin/bread-braille-shell'))
        shutil.rmtree(self.root / STATE / 'lock')
        (self.root / APPS_D / 'braille-shell.conf').unlink()
        self.sync()
        self.assertFalse(self.exists('usr/bin/bread-braille-shell'))
        self.assertFalse(self.exists('etc/dbus-1/system.d/braille-shell.conf'))
        self.assertEqual(self.read('mnt/profile/appmenu.xml'), MENU)

    def relabel_and_crash(self, **env):
        self.conf('braille-shell.conf', BS)
        self.sync()
        self.conf('braille-shell.conf', BS.replace('menu=braille shell', 'menu=shell'))
        return self.run_menu('sync', env=env)

    RELABELLED = BS_ROW.replace('name="braille shell" locName="braille shell"', 'name="shell" locName="shell"')

    def crash_and_damage(self, damage_staged):
        """Relabel (two menu rewrites), crash after the first, then damage the journal."""
        result = self.relabel_and_crash(BREAD_MENU_CRASH_AFTER='1')
        self.assertNotEqual(result.returncode, 0)
        shutil.rmtree(self.root / STATE / 'lock')
        journal = self.root / STATE / 'journal'
        backups = [p for p in (journal / 'before').iterdir() if not p.name.endswith('.absent')]
        self.assertEqual(len(backups), 2)
        backups[0].write_bytes(b'')
        backups[1].write_bytes(b'x' * len(MENU))
        if damage_staged:
            staged = sorted((journal / 'new').iterdir())
            self.assertEqual(len(staged), 2)
            staged[1].write_bytes(b'')

    @each_shell
    def test_damaged_backups_finish_the_transaction_forward(self):
        self.crash_and_damage(damage_staged=False)
        result = self.sync()
        self.assertIn('finishing the interrupted transaction', result.stderr)
        self.assertFalse(self.exists(f'{STATE}/journal'))
        self.assert_installed('braille_shell', self.RELABELLED)
        self.assertEqual(self.read(f'{STATE}/apps/braille_shell/row'), self.RELABELLED + '\n')
        snapshot = self.snapshot()
        self.sync()
        self.assertEqual(self.snapshot(), snapshot)

    @each_shell
    def test_damaged_backups_and_staged_files_keep_the_journal_until_purge(self):
        self.crash_and_damage(damage_staged=True)
        before = self.contents()
        result = self.sync(expect=1)
        self.assertIn('backups and staged files are damaged', result.stderr)
        self.assertEqual(self.contents(), before, 'nothing changed')
        self.assertTrue(self.exists(f'{STATE}/journal'))
        self.assertGreater(len(self.read('mnt/profile/appmenu.xml')), 0)
        result = self.run_menu('purge')
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn('discarding the damaged journal', result.stderr)
        self.assertFalse(self.exists(f'{STATE}/journal'))
        self.assert_absent('braille_shell')
        for menu in ('appmenu.xml', 'userprofile/appmenu.xml'):
            self.assertNotIn(BS_APP, self.read('mnt/profile/' + menu))
        # The conf is still there: the next sync installs it from scratch.
        self.sync()
        self.assert_installed('braille_shell', self.RELABELLED)

    @each_shell
    def test_crash_inside_the_state_swap_is_finished(self):
        row = BS_ROW.replace('name="braille shell" locName="braille shell"', 'name="shell" locName="shell"')
        for point in range(1, 7):
            with self.subTest(point=point):
                self.fresh()
                result = self.relabel_and_crash(BREAD_MENU_CRASH_IN_SWAP=str(point))
                if result.returncode == 0:
                    continue  # the swap has fewer moves than this point
                shutil.rmtree(self.root / STATE / 'lock')
                self.sync()
                self.assertFalse(self.exists(f'{STATE}/journal'))
                self.assertEqual(self.read(f'{STATE}/apps/braille_shell/row'), row + '\n')
                self.assertTrue(self.exists(f'{STATE}/env'))
                for menu in ('mnt/profile/appmenu.xml', 'mnt/profile/userprofile/appmenu.xml'):
                    self.assertEqual(self.read(menu).splitlines().count(row), 1)
                snapshot = self.snapshot()
                self.sync()
                self.assertEqual(self.snapshot(), snapshot)
                self.assertIn('app braille_shell ok', self.status())

    @each_shell
    def test_crash_after_retiring_the_journal_keeps_the_finished_transaction(self):
        # The crash leaves the journal with its backups and markers but without
        # ops and swap, as a power loss in the middle of deleting it would.
        result = self.relabel_and_crash(BREAD_MENU_CRASH_RETIRE='1')
        self.assertNotEqual(result.returncode, 0)
        journal = self.root / STATE / 'journal'
        self.assertTrue((journal / 'before').is_dir())
        self.assertFalse((journal / 'ops').exists())
        self.assertFalse((journal / 'swap').exists())
        shutil.rmtree(self.root / STATE / 'lock')
        finished = {k: v for k, v in self.contents().items() if not k.startswith(STATE + '/journal')}
        self.sync()
        self.assertFalse(journal.exists())
        self.assertEqual(self.contents(), finished, 'nothing rolled back')
        self.assert_installed('braille_shell', self.RELABELLED)

    @each_shell
    def test_a_run_waiting_for_the_lock_leaves_the_status_alone(self):
        boot = Path('/proc/sys/kernel/random/boot_id')
        boot_id = boot.read_text().strip() if boot.exists() else 'none'
        holder = subprocess.Popen(['sleep', '60'])
        self.addCleanup(holder.wait)
        self.addCleanup(holder.kill)
        (self.root / STATE / 'lock').mkdir(parents=True)
        (self.root / STATE / 'lock/pid').write_text(f'{holder.pid} {boot_id}\n')
        (self.root / 'tmp').mkdir()
        (self.root / 'tmp/bread-menuext.sync.status').write_text('result 0 ok\nholder\n')
        result = self.run_menu('sync', '--boot')
        self.assertEqual(result.returncode, 1)
        self.assertIn('holds the lock', result.stderr)
        self.assertEqual(self.status(), 'result 0 ok\nholder\n')
        self.assertTrue(self.exists(f'{STATE}/lock/pid'))

    @each_shell
    def test_stale_lock_from_a_dead_process_is_broken(self):
        dead = subprocess.Popen(['true'])
        dead.wait()
        boot = Path('/proc/sys/kernel/random/boot_id')
        boot_id = boot.read_text().strip() if boot.exists() else 'none'
        (self.root / STATE / 'lock').mkdir(parents=True)
        (self.root / STATE / 'lock/pid').write_text(f'{dead.pid} {boot_id}\n')
        self.conf('braille-shell.conf', BS)
        result = self.sync()
        self.assertIn('breaking stale lock', result.stderr)
        self.assertFalse(self.exists(f'{STATE}/lock'))


class Commands(SyncBase):
    @each_shell
    def test_require_fails_for_a_rejected_or_ignored_conf(self):
        conf = self.conf('braille-shell.conf', BS)
        conf.chmod(0o664)
        self.sync('--require', 'braille_shell', expect=5)
        self.sync('--require', 'package_manager')
        conf.chmod(0o644)
        (self.root / APPS_D).chmod(0o775)
        self.sync('--require', 'braille_shell', expect=5)
        (self.root / APPS_D).chmod(0o755)
        self.conf('braille-shell.conf', BS + 'color=blue\n')
        self.sync('--require', 'braille_shell', expect=5)
        # A system conf naming the service, and an activity clash, are not installs either.
        self.conf('braille-shell.conf', BS2)
        system = self.conf('other.conf', 'id=2004\napp_id=org.example.other\nname=other\nexec=/bin/other\n',
                           'etc/bread-menu/apps.d')
        self.sync('--require', 'braille_shell', expect=5)
        system.unlink()
        self.sync('--require', 'braille_shell')

    @each_shell
    def test_require(self):
        self.sync('--require', 'braille_shell')  # neither present nor tracked
        self.conf('braille-shell.conf', BS)
        self.sync('--require', 'braille_shell')
        self.sync('--require', 'braille_shell')
        self.sync('--require', 'package_manager')
        (self.root / APPS_D / 'braille-shell.conf').write_text(BS + 'bad\n')
        self.sync('--require', 'package_manager')
        self.sync('--require', 'braille_shell', expect=5)

    @each_shell
    def test_purge_and_status(self):
        (self.root / 'mnt/profile/userprofile/appmenu.xml').unlink()
        self.conf('braille-shell.conf', BS)
        self.conf('package-manager.conf', PM)
        self.sync()
        status = self.run_menu('status')
        self.assertEqual(status.returncode, 0)
        self.assertIn('tracked braille_shell activity=1004 conf=braille-shell.conf', status.stdout)
        self.assertIn('synthesized user menu', status.stdout)
        result = self.run_menu('purge')
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assert_absent('braille_shell')
        self.assert_absent('package_manager')
        self.assertFalse(self.exists('mnt/profile/userprofile/appmenu.xml'))
        self.assertEqual(self.read('mnt/profile/appmenu.xml'), MENU)
        self.assertEqual(sorted(p.name for p in (self.root / STATE).iterdir()), [])

    @each_shell
    def test_purge_respects_read_only(self):
        self.conf('braille-shell.conf', BS)
        self.sync()
        (self.root / 'proc/mounts').write_text('/dev/root / ext4 ro 0 0\n')
        self.assertEqual(self.run_menu('purge').returncode, 3)
        self.assert_installed('braille_shell', BS_ROW)

    def test_usage(self):
        for arguments in ([], ['frobnicate'], ['sync', '--require'], ['sync', '--require', 'Bad'],
                          ['check'], ['purge', '--boot'], ['sync', '--root', 'relative']):
            with self.subTest(arguments=arguments):
                result = subprocess.run(['sh', str(SCRIPT), *arguments], capture_output=True, text=True)
                self.assertEqual(result.returncode, 2, result.stderr)


def app(name, extra=''):
    """A registry file without id= for org.example.<name>."""
    return f'app_id=org.example.{name}\nname={name}\nexec=/opt/bin/{name}\n' + extra


class ActivityNumbers(SyncBase):
    def ids(self):
        return self.read(IDS) if self.exists(IDS) else ''

    @each_shell
    def test_the_launcher_passes_the_activity_d_bus_name_and_name(self):
        self.conf('notes.conf', 'app_id=org.example.notes\nname=notes (beta) 2.0\nexec=/usr/bin/env\nmenu=notes\nservice=notes\n')
        self.sync()
        run = subprocess.run(['sh', str(self.root / 'usr/bin/bread-notes')], capture_output=True, text=True, env={'PATH': '/usr/bin:/bin'})
        lines = run.stdout.splitlines()
        self.assertIn('BREAD_ACTIVITY=2000', lines)
        self.assertIn('BREAD_SERVICE=com.humanware.app.notes', lines)
        self.assertIn('BREAD_APP_NAME=notes (beta) 2.0', lines)

    @each_shell
    def test_numbers_are_allocated_kept_and_released(self):
        self.conf('b.conf', app('b', 'menu=b\nservice=b\n'))
        self.conf('c.conf', app('c'))
        self.sync()
        self.assertEqual(self.ids(), '2000 org.example.b\n2001 org.example.c\n')
        self.assertEqual(self.read(f'{STATE}/apps/b/activity'), '2000\n')
        self.assertEqual((self.root / IDS).stat().st_mode & 0o777, 0o644)
        snapshot = self.snapshot()
        self.sync()
        self.assertEqual(self.snapshot(), snapshot)
        # A new entry that sorts first gets the next number; the others keep theirs.
        self.conf('a.conf', app('a'))
        self.sync()
        self.assertEqual(self.ids(), '2000 org.example.b\n2001 org.example.c\n2002 org.example.a\n')
        self.assertEqual(self.read('usr/bin/bread-b'), "#!/bin/sh\nexport BREAD_ACTIVITY=2000\nexport BREAD_SERVICE=com.humanware.app.b\n"
                         "export BREAD_APP_NAME='b'\nexec /opt/bin/b\n")
        # A removed entry's number is free again; an invalid one keeps its own.
        (self.root / APPS_D / 'b.conf').unlink()
        self.conf('c.conf', app('c', 'color=blue\n'))
        self.sync()
        self.assertEqual(self.ids(), '2001 org.example.c\n2002 org.example.a\n')
        self.assertFalse(self.exists(f'{STATE}/apps/b'))
        self.conf('d.conf', app('d'))
        self.sync()
        self.assertEqual(self.ids(), '2000 org.example.d\n2001 org.example.c\n2002 org.example.a\n')
        self.conf('c.conf', app('c'))
        self.sync()
        self.assertEqual(self.ids(), '2000 org.example.d\n2001 org.example.c\n2002 org.example.a\n')
        for name in ('a.conf', 'c.conf', 'd.conf'):
            (self.root / APPS_D / name).unlink()
        self.sync()
        self.assertFalse(self.exists(IDS))

    @each_shell
    def test_an_explicit_id_is_honoured_and_never_takes_an_allocated_number(self):
        self.conf('a.conf', app('a'))
        self.conf('b.conf', 'id=2001\n' + app('b'))
        self.conf('c.conf', app('c'))
        self.sync()
        self.assertEqual(self.ids(), '2000 org.example.a\n2002 org.example.c\n')
        self.conf('d.conf', 'id=2000\n' + app('d'))
        self.conf('e.conf', 'id=2002\n' + app('e', 'menu=e\nservice=e\n'))
        self.sync(expect=4)
        self.assertIn('conf d.conf invalid id 2000 is allocated to org.example.a', self.status())
        self.assertIn('conf e.conf invalid id 2002 is allocated to org.example.c', self.status())
        self.assertFalse(self.exists(f'{STATE}/apps/e'))
        self.assertEqual(self.ids(), '2000 org.example.a\n2002 org.example.c\n')

    @each_shell
    def test_an_unreadable_registry_keeps_every_number(self):
        self.conf('a.conf', app('a'))
        self.sync()
        (self.root / APPS_D).chmod(0o777)
        self.sync()
        self.assertIn('registry opt ignored not-private', self.status())
        self.assertEqual(self.ids(), '2000 org.example.a\n')

    @each_shell
    def test_system_entries_need_an_id(self):
        self.conf('a.conf', app('a'), 'etc/bread-menu/apps.d')
        self.conf('b.conf', 'id=2100\n' + app('b'), 'etc/bread-menu/apps.d')
        self.sync(expect=4)
        self.assertIn('conf a.conf invalid system registry entries need id=', self.status())
        self.assertEqual(self.ids(), '')

    @each_shell
    def test_the_range_can_run_out(self):
        for name in ('a', 'b', 'c'):
            self.conf(name + '.conf', app(name))
        self.sync(expect=4, env={'BREAD_MENU_ID_MAX': '2001'})
        self.assertIn('conf c.conf invalid no free activity number', self.status())
        self.assertEqual(self.ids(), '2000 org.example.a\n2001 org.example.b\n')
        (self.root / APPS_D / 'a.conf').unlink()
        self.sync(env={'BREAD_MENU_ID_MAX': '2001'})
        self.assertEqual(self.ids(), '2000 org.example.c\n2001 org.example.b\n')


class Migration(SyncBase):
    """Readers that ran Package Manager's integrate.sh keep their menu, renamed to the new app_id."""

    def legacy(self, package, command, script=None, root=None):
        script = script or LEGACY[package]
        result = subprocess.run(['sh', str(script), command, str(root or self.root)], capture_output=True, text=True)
        self.assertEqual(result.returncode, 0, f'{package} {command}: {result.stderr}')

    def ship_new_confs(self):
        # The upgraded package ships a conf carrying menu= and service=.
        self.conf('package-manager.conf', PM)

    @staticmethod
    def renamed_in_profile(contents):
        # Sync renames Cellshock's old app_ids in the menus and configurations even when it adopts nothing.
        return {name: (data.replace(b'org.bread.menutest.1001', PM_APP.encode()) if name.startswith('mnt/profile/') else data, mode)
                for name, (data, mode) in contents.items()}

    @staticmethod
    def renamed(data):
        # The new name, and a launcher that passes the activity number, D-Bus name and name.
        return data.replace(b'org.bread.menutest.1001', PM_APP.encode()).replace(
            b'#!/bin/sh\nexec ', b"#!/bin/sh\nexport BREAD_ACTIVITY=1001\nexport BREAD_SERVICE=com.humanware.app.package_manager\n"
            b"export BREAD_APP_NAME='package manager'\nexec ")

    @each_shell
    def test_generated_files_match_integrate_sh_byte_for_byte(self):
        nls = MENU.replace('_APHQT40', '_NLSBR20')
        for firmware, model, menu in (('Braille_Reader 2.6.0_build5120', '_APHQT40', MENU),
                                      ('NLS_eReader 3.0.1_build3486', '_NLSBR20', nls.replace('0.60', '0.44')),
                                      ('NLS_eReader 3.1.0_build4432', '_NLSBR20', nls.replace('0.60', '0.71'))):
            with self.subTest(firmware=firmware):
                self.fresh(firmware, model, menu)
                legacy_root = self.root
                self.legacy('package-manager', 'install')
                self.fresh(firmware, model, menu)
                self.ship_new_confs()
                self.sync()
                for relative in GENERATED['package_manager']:
                    self.assertEqual((self.root / relative).read_bytes(),
                                     self.renamed((legacy_root / relative).read_bytes()), relative)
                for name in ('mnt/profile/appmenu.xml', 'mnt/profile/userprofile/appmenu.xml'):
                    self.assertEqual((self.root / name).read_bytes(), self.renamed((legacy_root / name).read_bytes()),
                                     name)
                # The legacy state also matches, so these readers migrate too.
                legacy_root, self.root = self.root, legacy_root
                self.ship_new_confs()
                self.sync()
                self.assertIn('app package_manager migrated', self.status())

    def migrate(self):
        self.legacy('package-manager', 'install')
        before = self.contents()
        self.ship_new_confs()
        self.sync()
        after = self.contents()
        for relative in [*GENERATED['package_manager'], 'mnt/profile/appmenu.xml', 'mnt/profile/userprofile/appmenu.xml']:
            if relative in before:
                self.assertEqual(after.get(relative, (None,))[0], self.renamed(before[relative][0]), relative)
            else:
                self.assertNotIn(relative, after)
        state = self.root / 'opt/var/lib/package-manager/integration'
        self.assertTrue((state / 'migrated').is_file())
        self.assertFalse((state / 'installed').exists())
        self.assertIn('app package_manager migrated', self.status())
        snapshot = self.snapshot()
        self.sync()
        self.assertEqual(self.snapshot(), snapshot)
        return before

    @each_shell
    def test_migration_keeps_menus_and_then_removes_cleanly(self):
        self.migrate()
        self.assertIn(PM_ROW, self.read('mnt/profile/appmenu.xml').splitlines())
        (self.root / APPS_D / 'package-manager.conf').unlink()
        self.sync()
        self.assert_absent('package_manager')
        for menu in ('appmenu.xml', 'userprofile/appmenu.xml'):
            self.assertEqual(self.read('mnt/profile/' + menu), MENU)

    @each_shell
    def test_migration_carries_the_synthesized_user_menu(self):
        (self.root / 'mnt/profile/userprofile/appmenu.xml').unlink()
        self.migrate()
        self.assertTrue(self.exists(f'{STATE}/menus/synthesized'))
        (self.root / APPS_D / 'package-manager.conf').unlink()
        self.sync()
        self.assertFalse(self.exists('mnt/profile/userprofile/appmenu.xml'))
        self.assertEqual(self.read('mnt/profile/appmenu.xml'), MENU)

    @each_shell
    def test_mismatched_legacy_state_is_a_conflict(self):
        self.legacy('package-manager', 'install')
        (self.root / 'opt/var/lib/package-manager/integration/model').write_text('_HWQT40\n')
        before = self.renamed_in_profile(self.contents())
        self.ship_new_confs()
        self.conf('braille-shell.conf', BS_SERVICE)
        self.sync(expect=4)
        self.assertIn('app package_manager conflict legacy integration was made for another firmware or model',
                      self.status())
        for relative in GENERATED['package_manager']:
            self.assertEqual(self.contents()[relative], before[relative])
        self.assertTrue(self.exists('opt/var/lib/package-manager/integration/installed'))
        self.assert_policy_only()

    @each_shell
    def test_legacy_state_is_not_adopted_by_a_conf_without_menu(self):
        self.legacy('package-manager', 'install')
        before = self.renamed_in_profile(self.contents())
        self.conf('package-manager.conf', PM.replace('menu=package manager\n', ''))
        self.sync(expect=4)
        self.assertIn('app package_manager conflict legacy integration has a menu row', self.status())
        del before[APPS_D + '/package-manager.conf']
        self.assertEqual({k: v for k, v in self.contents().items() if k in before}, before)
        self.assertTrue(self.exists('opt/var/lib/package-manager/integration/installed'))

    @each_shell
    def test_package_manager_stock_slot_waits_for_its_legacy_removal(self):
        self.executable('usr/sbin/readEeprom', 'echo _APHQT40')
        self.legacy('package-manager', 'install', LEGACY_STOCK)
        self.assertTrue(self.exists('usr/bin/wiki'))
        before = self.contents()
        self.conf('package-manager.conf', PM)
        self.sync(expect=4)
        self.assertIn('app package_manager legacy-pending', self.status())
        self.assertEqual({k: v for k, v in self.contents().items() if k in before}, before)
        self.assertFalse(self.exists('usr/bin/bread-package-manager'))
        self.sync('--require', 'package_manager', expect=5)
        # The postinst runs the frozen legacy removal first.
        self.legacy('package-manager', 'remove', LEGACY_STOCK)
        self.sync('--require', 'package_manager')
        self.assertFalse(self.exists('usr/bin/wiki'))
        self.assert_installed('package_manager', PM_ROW)


GXX = shutil.which('g++')


@unittest.skipUnless(GXX and shutil.which('sh'), 'host g++ required')
class ParserParity(unittest.TestCase):
    """bread-menu check and the preload's parse_text agree on every conf.

    Uses the `menuext-logic check FILE` harness from tests/menuext-logic.cpp
    (or BREAD_MENU_PARSE_HARNESS); skips when it does not offer that command."""

    CASES = [
        PM + 'group=tools\n', PM + 'group=Mess_AppOnlineServiceMenu\n', PM + 'group=\n', PM + 'group=a<b\n',
        PM + 'group=' + 'g' * 64 + '\n', PM + 'group=' + 'g' * 65 + '\n', BS_SERVICE + 'group=tools\n',
        PM + 'group=tools\ngroup=more\n', PM.replace('service=package_manager', 'service=') + 'group=a<b\n',
        BS, PM, BS_SERVICE, BS.replace(BS_APP, 'org.bread.menutest.1002'), BS.replace('id=1004\n', ''), BS.replace('id=1004', 'id='),
        BS.replace('id=1004', 'id=1500'), BS.replace('id=1004', 'id=1001'), PM.replace(PM_APP, 'org.example.pm'),
        BS.replace('id=1004', 'id=01004'), BS.replace('id=1004', 'id=999'), BS.replace('id=1004', 'id=2000'),
        BS_SERVICE.replace(BS_APP, 'org.example.app'),
        BS_SERVICE.replace(BS_APP, 'org.bread.other.1004'),
        BS_SERVICE.replace(BS_APP, 'org.example'),
        BS_SERVICE.replace(BS_APP, 'org.ex-ample.app'),
        BS_SERVICE.replace(BS_APP, 'org.example.a' + 'b' * 83),
        BS_SERVICE.replace(BS_APP, 'org.example.a' + 'b' * 84),
        BS_SERVICE.replace('service=braille_shell', 'service=' + 'b' * 49),
        BS_SERVICE + 'extensions=.sh\n',
        'id=2010\napp_id=org.example.fmarg\nname=fmarg\nexec=/opt/bin/fmarg\nextensions=.txt|.BRF\n',
        'id=2010\napp_id=org.example.a\nname=a\nexec=/bin/a\nextensions_mode=override\nextensions=.txt\n',
        'id=2010\napp_id=org.example.a\nname=a\nexec=/bin/a\nextensions_mode=other\nextensions=.txt\n',
        'id=2010\napp_id=org.example.a\nname=a\nexec=/bin/a\nextensions_mode=fallback\n',
        'id=2010\napp_id=org.example.a\nname=a\nexec=/bin/a\nextensions=\n',
        'id=2010\napp_id=org.example.a\nname=a\nexec=/bin/a\nextensions=.txt|.txt\n',
        'id=2010\napp_id=org.example.a\nname=a\nexec=/bin/a\nextensions=.txt||.brf\n',
        'id=2010\napp_id=org.example.a\nname=a\nexec=/bin/a\nextensions=' + '|'.join(f'.e{i}' for i in range(33)) + '\n',
        'id=2010\napp_id=org.example.a\nname=a\nexec=/bin/a\nextensions=.abcdefghijklmnop\n',
        '# comment\n\nid=2010\napp_id=org.example.a\nname=a\nexec=/bin/a',
        'id=99\napp_id=org.example.a\nname=a\nexec=/bin/a\n',
        'id=65536\napp_id=org.example.a\nname=a\nexec=/bin/a\n',
        'id=000000000000000000001010\napp_id=org.example.a\nname=a\nexec=/bin/a\n',
        'id=+2010\napp_id=org.example.a\nname=a\nexec=/bin/a\n',
        'id=2010\napp_id=com.humanware.a\nname=a\nexec=/bin/a\n',
        'id=2010\napp_id=ab\nname=a\nexec=/bin/a\n',
        'id=2010\napp_id=org.example.a\nname=a;b\nexec=/bin/a\n',
        'id=2010\napp_id=org.example.a\nname=' + 'n' * 65 + '\nexec=/bin/a\n',
        'id=2010\napp_id=org.example.a\nname=a\nexec=bin/a\n',
        'id=2010\napp_id=org.example.a\nname=a\nexec=/bin/a;reboot\n',
        'id=2010\napp_id=org.example.a\nname=a\nexec=/bin/a\ncolor=blue\n',
        'id=2010\napp_id=org.example.a\nname=a\nexec=/bin/a\nname=b\n',
        'id=2010\napp_id=org.example.a\nname=a\nexec=/bin/a\nmalformed\n',
        'id=2010\r\napp_id=org.example.a\nname=a\nexec=/bin/a\n',
        'id=2010\napp_id=org.example.a\nname=a\nexec=/bin/a\n\x00\n',
        'id=2010\napp_id=org.bread\nname=a\nexec=/bin/a\n',
        'id=2010\napp_id=org.breadx.a\nname=a\nexec=/bin/a\n',
        'id=01010\napp_id=org.bread.x.2010\nname=a\nexec=/bin/a\n',
        BS.replace('service=braille_shell\n', ''),
        BS.replace('menu=braille shell\n', ''),
        BS.replace('menu=braille shell', 'menu='),
        BS.replace('service=braille_shell', 'service='),
        BS.replace('service=braille_shell', 'service=Braille'),
        BS.replace('service=braille_shell', 'service=1braille'),
        BS.replace('service=braille_shell', 'service=' + 'b' * 49),
        BS.replace('service=braille_shell', 'service=' + 'b' * 48),
        BS.replace('menu=braille shell', 'menu=braille "shell"'),
        BS.replace(BS_APP, 'org.bread.other.1004'),
        BS.replace('id=1004', 'id=01004'),
        # BusyBox awk keeps a backslash written inside a bracket expression.
        r'id=2010' '\n' r'app_id=org.example.a' '\n' r'name=a' '\n' r'exec=/bin/a\b' '\n',
        r'id=2010' '\n' r'app_id=org.example.a' '\n' r'name=a' '\n' r'exec=/bin/a\/b' '\n',
        r'id=2010' '\n' r'app_id=org.example.a\b' '\n' r'name=a' '\n' r'exec=/bin/a' '\n',
        r'id=2010' '\n' r'app_id=org.example.a' '\n' r'name=a\b' '\n' r'exec=/bin/a' '\n',
        r'id=2010' '\n' r'app_id=org.example.a' '\n' r'name=a' '\n' r'exec=/bin/a' '\n' r'extensions=.t\x' '\n',
        r'id=1\010' '\n' r'app_id=org.example.a' '\n' r'name=a' '\n' r'exec=/bin/a' '\n',
        BS.replace('menu=braille shell', r'menu=braille\shell'),
        BS.replace('service=braille_shell', r'service=braille\_shell'),
    ]

    @classmethod
    def setUpClass(cls):
        cls.build = tempfile.TemporaryDirectory(prefix='menu-parity-')
        harness = os.environ.get('BREAD_MENU_PARSE_HARNESS')
        if not harness:
            harness = str(Path(cls.build.name) / 'menuext-logic')
            source = BASE / 'menuext/source'
            built = subprocess.run([GXX, '-std=c++17', '-O1', '-Wall', '-Wextra', '-Werror', '-I', str(source),
                                    str(BASE / 'tests/menuext-logic.cpp'), str(source / 'menuext.cpp'),
                                    '-ldl', '-lpthread', '-o', harness], capture_output=True, text=True)
            cls.built = built
        cls.harness = harness

    def test_harness_builds_and_checks(self):
        built = getattr(self, 'built', None)
        if built is not None:
            self.assertEqual(built.returncode, 0, 'menuext-logic does not build: ' + built.stderr[-2000:])
        probe = Path(self.build.name) / 'probe.conf'
        probe.write_text(BS)
        result = subprocess.run([self.harness, 'check', str(probe)], capture_output=True, text=True)
        self.assertEqual(result.stdout.strip(), 'ok', result.stderr)

    @classmethod
    def tearDownClass(cls):
        cls.build.cleanup()

    def test_launcher_and_baker_pass_the_same_environment(self):
        # Baker starts an app through its activity table (launch_command), or a menu row through
        # bread-menu's launcher: either way it learns its number, D-Bus name and name alike.
        conf = 'id=2100\napp_id=org.example.notes\nname=notes (beta) 2.0\nexec=/usr/bin/env\nmenu=notes\nservice=notes\n'
        work = Path(self.build.name)
        (work / 'notes.conf').write_text(conf)
        command = subprocess.run([self.harness, 'launch', str(work / 'notes.conf')], capture_output=True, text=True)
        self.assertEqual(command.returncode, 0, command.stdout + command.stderr)
        baker = subprocess.run(['/bin/sh', '-c', command.stdout.strip()], capture_output=True, text=True, env={'PATH': '/usr/bin:/bin'})
        sync = Install('test_fresh_install_writes_everything_in_registry_order')   # for its fake reader
        sync.setUp()
        try:
            sync.conf('notes.conf', conf)
            sync.sync()
            launcher = subprocess.run(['sh', str(sync.root / 'usr/bin/bread-notes')], capture_output=True, text=True, env={'PATH': '/usr/bin:/bin'})
        finally:
            sync.doCleanups()
        bread = lambda out: sorted(line for line in out.splitlines() if line.startswith('BREAD_'))
        self.assertEqual(bread(baker.stdout), ['BREAD_ACTIVITY=2100', 'BREAD_APP_NAME=notes (beta) 2.0', 'BREAD_SERVICE=com.humanware.app.notes'])
        self.assertEqual(bread(launcher.stdout), bread(baker.stdout))

    def test_reserved_tables_match(self):
        native = re.findall(r'\{(\d+), "([^"]+)"\}', (BASE / 'menuext/source/menuext.h').read_text().split('reserved_ids[] = {', 1)[1].split('};', 1)[0])
        shell = re.findall(r'reserved\["(\d+)"\] = "([^"]+)"', SCRIPT.read_text())
        self.assertEqual(shell, native)
        self.assertEqual(len(native), 5)

    def test_shell_and_preload_agree(self):
        path = Path(self.build.name) / 'case.conf'
        for text in self.CASES:
            path.write_bytes(text.encode())
            path.chmod(0o644)
            native = subprocess.run([self.harness, 'check', str(path)], capture_output=True, text=True)
            self.assertIn(native.returncode, (0, 1), native.stdout + native.stderr)
            for label, shell, tools in VARIANTS:
                with self.subTest(text=text, shell=label):
                    shell_result = subprocess.run([*shell, str(SCRIPT), 'check', str(path)],
                                                  capture_output=True, text=True, env=dict(os.environ, **tools))
                    self.assertEqual(shell_result.returncode, native.returncode)
                    self.assertEqual(shell_result.stdout.strip(), native.stdout.strip())


if __name__ == '__main__':
    unittest.main()
