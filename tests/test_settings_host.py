"""bread-settings, the Settings host, through real ELF interposition on a fake toolkit.

The fixture library stands in for libBaseApp and libhwcommon; the driver is
named SystemSettings. The host is compiled with the fixture's fingerprints as
its pins, so the profile checks run for real.
"""
from pathlib import Path
import hashlib
import os
import resource
import shutil
import signal
import subprocess
import tempfile
import time
import unittest

ROOT = Path(__file__).resolve().parents[1]
SOURCE = ROOT / 'menuext/source'
TESTS = ROOT / 'tests'
CXX = shutil.which('g++')


def digest(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


@unittest.skipUnless(CXX and shutil.which('gcc'), 'needs a host C/C++ compiler')
class SettingsHost(unittest.TestCase):
    toolkit31 = False

    @classmethod
    def setUpClass(cls):
        work = tempfile.TemporaryDirectory(prefix='bread-settings-')
        cls.addClassCleanup(work.cleanup)
        cls.root = Path(work.name)
        define = ['-DFIXTURE_NLS31'] if cls.toolkit31 else []
        subprocess.run([CXX, '-std=c++17', '-shared', '-fPIC', '-O1', *define, str(TESTS / 'settings-fixture.cpp'),
                        '-Wl,-soname,libBaseApp.so', '-ldl', '-o', str(cls.root / 'libBaseApp.so')], check=True)
        (cls.root / 'libhwcommon.so').symlink_to('libBaseApp.so')
        (cls.root / 'driver.cpp').write_text(
            'extern "C" int fixture_run(const char *);\n'
            'int main(int argc, char **argv) { return fixture_run(argc > 1 ? argv[1] : "plain"); }\n')
        subprocess.run([CXX, '-std=c++17', str(cls.root / 'driver.cpp'), '-L', str(cls.root), '-lBaseApp',
                        f'-Wl,-rpath,{cls.root}', '-o', str(cls.root / 'driver')], check=True)
        cls.plugins = cls.root / 'plugins'
        cls.plugins.mkdir()
        subprocess.run(['gcc', '-std=c11', '-shared', '-fPIC', '-Wall', '-Werror', '-I', str(SOURCE),
                        str(TESTS / 'settings-plugin.c'), '-o', str(cls.plugins / 'test-plugin.so')], check=True)
        cls.host = {}

    def build_host(self, pins='good'):
        if pins in self.host:
            return self.host[pins]
        fixture = digest(self.root / 'libBaseApp.so')
        exe = digest(self.root / 'driver') if pins != 'bad-exe' else '0' * 64
        base = fixture if pins not in ('bad-base', 'menus') else '0' * 64
        menus = fixture if pins == 'menus' else '1' * 64
        prefix = 'NLS31' if self.toolkit31 else 'NLS'
        out = self.root / f'host-{pins}.so'
        cmd = [CXX, '-std=c++17', '-shared', '-fPIC', '-O1', '-Wall', '-Wextra', '-Werror', '-fvisibility=hidden',
               '-I', str(SOURCE),
               f'-D{prefix}_SETTINGS_EXECUTABLE_SHA256="{exe}"',
               f'-D{prefix}_SETTINGS_BASEAPP_SHA256="{base}"',
               f'-D{prefix}_SETTINGS_BASEAPP_MENUS_SHA256="{menus}"',
               f'-D{prefix}_SETTINGS_HWCOMMON_SHA256="{fixture}"',
               f'-DBREAD_SETTINGS_ETC_DIR="{self.root}/etc"',
               f'-DBREAD_SETTINGS_OPT_DIR="{self.root}/opt"',
               f'-DBREAD_SETTINGS_PLUGIN_PREFIX="{self.plugins}/"',
               '-DBREAD_SETTINGS_STATUS_SECONDS=2', '-DBREAD_SETTINGS_CHANGE_SECONDS=3',
               f'-DBREAD_SETTINGS_DEBUG_MARKER="{self.root}/state/debug"',
               f'-DBREAD_SETTINGS_TRACE="{self.root}/state/trace"',
               str(SOURCE / 'settings.cpp'), '-ldl', '-o', str(out)]
        subprocess.run(cmd, check=True)
        self.host[pins] = out
        return out

    def setUp(self):
        for name in ('etc', 'opt', 'state'):
            shutil.rmtree(self.root / name, ignore_errors=True)
            (self.root / name).mkdir()
        self.log = self.root / 'state/log'
        self.plugin_log = self.root / 'state/plugin'

    def command(self, name, body):
        path = self.root / 'state' / name
        path.write_text('#!/bin/sh\n' + body)
        path.chmod(0o755)
        return str(path)

    def switch(self, name='ssh', initial='off', status_exit=None, change_exit=0, message=''):
        """A fake controller with status/toggle/on/off verbs and state in a file."""
        state = self.root / 'state' / f'{name}.state'
        state.write_text(initial)
        status = f'[ "$(cat {state})" = on ] && exit 0; exit 3\n' if status_exit is None else f'exit {status_exit}\n'
        change = (f'echo "$0 $*" >>{self.log}\n'
                  f'[ {change_exit} = 0 ] || {{ echo "{message}" >&2; exit {change_exit}; }}\n'
                  f'case "$1" in on) echo on >{state};; off) echo off >{state};;\n'
                  f'toggle) if [ "$(cat {state})" = on ]; then echo off >{state}; else echo on >{state}; fi;; esac\n')
        return self.command(f'{name}-control', f'case "$1" in status) {status};; *) {change};; esac\n'), state

    def entry(self, where, name, text, mode=0o644):
        path = self.root / where / name
        path.write_text(text)
        path.chmod(mode)
        return path

    def run_ui(self, mode='plain', program='SystemSettings', pins='good', ignore_sigchld=False, **env):
        host = self.build_host(pins)
        environment = dict(os.environ, LD_PRELOAD=str(host), LD_LIBRARY_PATH=str(self.root),
                           UI_PLUGIN_LOG=str(self.plugin_log), **env)
        p = subprocess.run([program, mode], executable=str(self.root / 'driver'), env=environment,
                           capture_output=True, text=True, timeout=60,
                           preexec_fn=(lambda: signal.signal(signal.SIGCHLD, signal.SIG_IGN)) if ignore_sigchld else None)
        self.assertEqual(p.returncode, 0, p.stdout + p.stderr)
        self.assertIn(f'PASS {mode}', p.stdout)
        return dict(line.split('=', 1) for line in p.stdout.splitlines() if '=' in line)

    def calls(self):
        return self.log.read_text().splitlines() if self.log.exists() else []

    # ------------------------------------------------------------ tests

    def test_no_entries_leaves_the_root_stock(self):
        out = self.run_ui()
        self.assertEqual(out['root'], 'Language|Speech|Mess_Close')
        self.assertEqual(out['rebuilt'], 'Language|Mess_Close')
        self.assertEqual(out['errors'], '0')

    def test_toggle_entry_adds_one_row_per_page_after_the_stock_rows(self):
        ctl, _ = self.switch()
        self.entry('opt', 'ssh.conf', f'type=toggle\npage=Developer options\nlabel=SSH\n'
                                      f'status={ctl} status\ntoggle={ctl} toggle\n')
        out = self.run_ui()
        self.assertEqual(out['root'], 'Language|Speech|Developer options|Mess_Close')
        self.assertEqual(out['page'], 'Developer options:SSH [Mess_On/Mess_Off]|Mess_Back')
        self.assertEqual(out['again'], 'Language|Speech|Developer options|Mess_Close')
        self.assertEqual(out['rebuilt'], 'Language|Developer options|Mess_Close')
        self.assertEqual(out['errors'], '0')

    def test_close_stays_last_when_the_firmware_adds_it_after_the_first_show(self):
        ctl, _ = self.switch()
        self.entry('opt', 'ssh.conf', f'type=toggle\npage=Developer options\nlabel=SSH\n'
                                      f'status={ctl} status\ntoggle={ctl} toggle\n')
        out = self.run_ui(UI_CLOSE_LATE='1')
        self.assertEqual(out['root'], 'Language|Speech|Developer options|Mess_Close')
        self.assertEqual(out['again'], 'Language|Speech|Developer options|Mess_Close')

    def test_rows_go_above_a_close_row_the_firmware_adds_as_an_ordinary_row(self):
        ctl, _ = self.switch()
        self.entry('opt', 'ssh.conf', f'type=toggle\npage=Developer options\nlabel=SSH\n'
                                      f'status={ctl} status\ntoggle={ctl} toggle\n')
        out = self.run_ui(UI_CLOSE_ROW='1')
        self.assertEqual(out['root'], 'Language|Speech|Developer options|Mess_Close')
        self.assertEqual(out['again'], 'Language|Speech|Developer options|Mess_Close')

    def test_switching_on_runs_toggle_and_reads_the_state_back(self):
        ctl, state = self.switch()
        self.entry('opt', 'ssh.conf', f'type=toggle\npage=Developer options\nlabel=SSH\n'
                                      f'status={ctl} status\ntoggle={ctl} toggle\n')
        out = self.run_ui(UI_FLIP='SSH')
        self.assertEqual(out['state'], 'SSH [Mess_On/Mess_Off]=on')
        self.assertEqual(state.read_text().strip(), 'on')
        self.assertEqual(self.calls(), [f'{ctl} toggle'])
        self.assertEqual(out['errors'], '0')

    def test_on_and_off_commands_are_used_when_given(self):
        ctl, state = self.switch(initial='on')
        self.entry('opt', 'wifi.conf', f'type=toggle\npage=Network\nlabel=Radio\non_label=Enabled\noff_label=Disabled\n'
                                       f'status={ctl} status\non={ctl} on\noff={ctl} off\n')
        out = self.run_ui(UI_FLIP='Radio')
        self.assertEqual(out['page'], 'Network:Radio [Enabled/Disabled]|Mess_Back')
        self.assertEqual(out['state'], 'Radio [Enabled/Disabled]=off')
        self.assertEqual(state.read_text().strip(), 'off')
        self.assertEqual(self.calls(), [f'{ctl} off'])

    def test_failed_change_restores_the_switch_and_shows_the_command_message(self):
        ctl, state = self.switch(change_exit=1, message='Profile is read-only')
        self.entry('opt', 'ssh.conf', f'type=toggle\npage=Developer options\nlabel=SSH\n'
                                      f'status={ctl} status\ntoggle={ctl} toggle\n')
        out = self.run_ui(UI_FLIP='SSH')
        self.assertEqual(out['state'], 'SSH [Mess_On/Mess_Off]=off')
        self.assertEqual(state.read_text().strip(), 'off')
        self.assertEqual(out['errors'], '1')
        self.assertEqual(out['last_error'], 'Profile is read-only')

    def test_silent_failure_gets_the_firmware_error_message(self):
        ctl, _ = self.switch(change_exit=2)
        self.entry('opt', 'ssh.conf', f'type=toggle\npage=Developer options\nlabel=SSH\n'
                                      f'status={ctl} status\ntoggle={ctl} toggle\n')
        out = self.run_ui(UI_FLIP='SSH')
        self.assertEqual(out['last_error'], 'Mess_Error')  # the firmware's own error text

    def test_toggle_is_skipped_when_the_state_already_matches(self):
        ctl, state = self.switch()
        self.entry('opt', 'ssh.conf', f'type=toggle\npage=Developer options\nlabel=SSH\n'
                                      f'status={ctl} status\ntoggle={ctl} toggle\n')
        # Changed behind the open page: the row says off, the service is on.
        flip = self.command('turn-on', f'echo on >{state}\nexit 0\n')
        out = self.run_ui(UI_FLIP='SSH', UI_BEFORE_FLIP=flip)
        self.assertEqual(out['errors'], '0')
        self.assertEqual(out['state'], 'SSH [Mess_On/Mess_Off]=on')
        self.assertEqual(self.calls(), [])

    def test_unknown_status_shows_off_and_a_change_reports_the_error(self):
        ctl, _ = self.switch(status_exit=1)
        self.entry('opt', 'ssh.conf', f'type=toggle\npage=Developer options\nlabel=SSH\n'
                                      f'status={ctl} status\ntoggle={ctl} toggle\n')
        out = self.run_ui(UI_FLIP='SSH')
        self.assertEqual(out['state'], 'SSH [Mess_On/Mess_Off]=off')
        self.assertEqual(out['errors'], '1')

    def test_slow_status_command_is_killed_at_the_deadline(self):
        slow = self.command('slow', 'sleep 30\n')
        self.entry('opt', 'slow.conf', f'type=toggle\npage=Slow\nlabel=Thing\nstatus={slow}\ntoggle={slow}\n')
        out = self.run_ui()
        self.assertEqual(out['page'], 'Slow:Thing [Mess_On/Mess_Off]|Mess_Back')

    def test_daemon_started_by_a_command_is_neither_waited_for_nor_killed(self):
        ctl, state = self.switch()
        pidfile = self.root / 'state/daemon.pid'
        start = self.command('start-daemon', f'sleep 20 &\necho $! >{pidfile}\necho on >{state}\nexit 0\n')
        self.entry('opt', 'svc.conf', f'type=toggle\npage=P\nlabel=Service\nstatus={ctl} status\non={start}\noff={ctl} off\n')
        began = time.monotonic()
        out = self.run_ui(UI_FLIP='Service')
        self.assertLess(time.monotonic() - began, 15)
        self.assertEqual(out['state'], 'Service [Mess_On/Mess_Off]=on')
        pid = int(pidfile.read_text())
        self.addCleanup(lambda: subprocess.run(['kill', str(pid)], capture_output=True))
        os.kill(pid, 0)  # still running

    def test_rows_on_one_page_follow_file_names_and_pages_keep_first_appearance(self):
        ctl, _ = self.switch()
        self.entry('opt', 'b.conf', f'type=toggle\npage=Developer options\nlabel=Second\nstatus={ctl} status\ntoggle={ctl} toggle\n')
        self.entry('opt', 'a.conf', f'type=toggle\npage=Developer options\nlabel=First\nstatus={ctl} status\ntoggle={ctl} toggle\n')
        self.entry('opt', 'c.conf', f'type=toggle\npage=Accessibility\nlabel=Third\nstatus={ctl} status\ntoggle={ctl} toggle\n')
        out = self.run_ui()
        self.assertEqual(out['root'], 'Language|Speech|Developer options|Accessibility|Mess_Close')

    def test_etc_entry_shadows_the_opt_entry_of_the_same_name(self):
        ctl, _ = self.switch()
        self.entry('opt', 'ssh.conf', f'type=toggle\npage=Old\nlabel=SSH\nstatus={ctl} status\ntoggle={ctl} toggle\n')
        self.entry('etc', 'ssh.conf', f'type=toggle\npage=Developer options\nlabel=SSH\nstatus={ctl} status\ntoggle={ctl} toggle\n')
        self.assertEqual(self.run_ui()['root'], 'Language|Speech|Developer options|Mess_Close')

    def test_a_broken_etc_entry_still_hides_its_opt_entry(self):
        ctl, _ = self.switch()
        self.entry('opt', 'ssh.conf', f'type=toggle\npage=Old\nlabel=SSH\nstatus={ctl} status\ntoggle={ctl} toggle\n')
        self.entry('etc', 'ssh.conf', 'not a key value line\n')
        self.assertEqual(self.run_ui()['root'], 'Language|Speech|Mess_Close')

    def test_invalid_entries_are_ignored(self):
        ctl, _ = self.switch()
        good = f'type=toggle\npage=P\nlabel=L\nstatus={ctl} status\ntoggle={ctl} toggle\n'
        bad = {
            'writable.conf': (good, 0o666),
            'Upper.conf': (good, 0o644),
            'shell.conf': (f'type=toggle\npage=P\nlabel=L\nstatus={ctl} status; reboot\ntoggle={ctl} toggle\n', 0o644),
            'relative.conf': ('type=toggle\npage=P\nlabel=L\nstatus=ssh-control status\ntoggle=ssh-control toggle\n', 0o644),
            'both.conf': (f'type=toggle\npage=P\nlabel=L\nstatus={ctl} status\ntoggle={ctl} toggle\non={ctl} on\noff={ctl} off\n', 0o644),
            'half.conf': (f'type=toggle\npage=P\nlabel=L\nstatus={ctl} status\non={ctl} on\n', 0o644),
            'unknown.conf': (good + 'colour=red\n', 0o644),
            'twice.conf': (good + 'label=again\n', 0o644),
            'nopage.conf': (f'type=toggle\nlabel=L\nstatus={ctl} status\ntoggle={ctl} toggle\n', 0o644),
            'spaces.conf': (f'type=toggle\npage=P\nlabel=L\nstatus={ctl}  status\ntoggle={ctl} toggle\n', 0o644),
            'other.txt': (good, 0o644),
        }
        for name, (text, mode) in bad.items():
            self.entry('opt', name, text, mode)
        self.assertEqual(self.run_ui()['root'], 'Language|Speech|Mess_Close')

    def test_symlinked_entry_is_ignored(self):
        ctl, _ = self.switch()
        target = self.entry('state', 'real.conf', f'type=toggle\npage=P\nlabel=L\nstatus={ctl} status\ntoggle={ctl} toggle\n')
        (self.root / 'opt/link.conf').symlink_to(target)
        self.assertEqual(self.run_ui()['root'], 'Language|Speech|Mess_Close')

    def test_wrong_program_or_pins_leave_everything_stock(self):
        ctl, _ = self.switch()
        self.entry('opt', 'ssh.conf', f'type=toggle\npage=Developer options\nlabel=SSH\nstatus={ctl} status\ntoggle={ctl} toggle\n')
        self.entry('opt', 'plugin.conf', f'type=plugin\nlibrary={self.plugins}/test-plugin.so\n')
        for kwargs in ({'program': 'Notes'}, {'pins': 'bad-exe'}, {'pins': 'bad-base'}):
            with self.subTest(**kwargs):
                self.assertEqual(self.run_ui(**kwargs)['root'], 'Language|Speech|Mess_Close')
                self.assertFalse(self.plugin_log.exists())

    def test_the_earlier_menu_patched_libbaseapp_is_pinned_too(self):
        ctl, _ = self.switch()
        self.ssh_entry(ctl)
        self.assertEqual(self.run_ui(pins="menus")["root"], "Language|Speech|Developer options|Mess_Close")

    def test_plugin_receives_every_toolkit_event(self):
        self.entry('opt', 'plugin.conf', f'type=plugin\nlibrary={self.plugins}/test-plugin.so\n')
        out = self.run_ui()
        log = self.plugin_log.read_text().splitlines()
        profile = 2 if self.toolkit31 else 1
        self.assertEqual(log[0], f'init 1 {profile}')
        self.assertEqual(log[1], 'created root')
        self.assertIn('added root', log)
        self.assertIn('created-child other', log)
        self.assertIn('show root', log)
        self.assertIn('show other', log)
        self.assertIn('cleared root', log)
        self.assertEqual(log[-1], 'destroyed root')
        self.assertEqual(out['other_shown'], 'yes')

    def test_plugin_can_take_over_a_show(self):
        self.entry('opt', 'plugin.conf', f'type=plugin\nlibrary={self.plugins}/test-plugin.so\n')
        self.assertEqual(self.run_ui(UI_PLUGIN_CLAIM='1')['other_shown'], 'no')

    def test_shared_show_overload_is_handled_too(self):
        ctl, _ = self.switch()
        self.entry('opt', 'ssh.conf', f'type=toggle\npage=Developer options\nlabel=SSH\nstatus={ctl} status\ntoggle={ctl} toggle\n')
        self.entry('opt', 'plugin.conf', f'type=plugin\nlibrary={self.plugins}/test-plugin.so\n')
        out = self.run_ui('shared', UI_PLUGIN_CLAIM='1')
        self.assertEqual(out['root'], 'Language|Speech|Developer options|Mess_Close')

    def test_declining_or_unsafe_plugins_are_not_used(self):
        outside = self.root / 'state/elsewhere.so'
        shutil.copy(self.plugins / 'test-plugin.so', outside)
        self.entry('opt', 'outside.conf', f'type=plugin\nlibrary={outside}\n')
        self.entry('opt', 'missing.conf', f'type=plugin\nlibrary={self.plugins}/missing.so\n')
        self.assertEqual(self.run_ui()['other_shown'], 'yes')
        self.assertFalse(self.plugin_log.exists())
        self.entry('opt', 'plugin.conf', f'type=plugin\nlibrary={self.plugins}/test-plugin.so\n')
        self.run_ui(UI_PLUGIN_DECLINE='1', UI_PLUGIN_CLAIM='1')
        self.assertEqual(self.plugin_log.read_text().splitlines(), ['init 1 %d' % (2 if self.toolkit31 else 1)])

    def test_second_constructor_variant_is_interposed(self):
        ctl, _ = self.switch()
        self.entry('opt', 'ssh.conf', f'type=toggle\npage=Developer options\nlabel=SSH\nstatus={ctl} status\ntoggle={ctl} toggle\n')
        self.assertEqual(self.run_ui(UI_CTOR2='1')['root'], 'Language|Speech|Developer options|Mess_Close')


    # ------------------------------------------------------------ review cases

    def ssh_entry(self, ctl, where='opt', name='ssh.conf'):
        return self.entry(where, name, f'type=toggle\npage=Developer options\nlabel=SSH\n'
                                       f'status={ctl} status\ntoggle={ctl} toggle\n')

    def test_toggle_is_not_run_when_the_state_is_unknown(self):
        ctl, state = self.switch(initial='on', status_exit=1)
        self.ssh_entry(ctl)
        out = self.run_ui(UI_FLIP='SSH')
        self.assertEqual(self.calls(), [])
        self.assertEqual(state.read_text().strip(), 'on')
        self.assertEqual(out['errors'], '1')

    def test_status_error_output_is_the_message_when_the_state_is_unknown(self):
        status = self.command('status', 'echo "Profile is read-only" >&2\nexit 1\n')
        self.entry('opt', 'ssh.conf', f'type=toggle\npage=P\nlabel=SSH\nstatus={status}\ntoggle={status}\n')
        self.assertEqual(self.run_ui(UI_FLIP='SSH')['last_error'], 'Profile is read-only')

    def test_waiting_for_a_command_does_not_spin(self):
        ctl, state = self.switch()
        slow = self.command('slow-on', f'exec 2>/dev/null\nsleep 2\necho on >{state}\n')
        self.entry('opt', 'svc.conf', f'type=toggle\npage=P\nlabel=Service\nstatus={ctl} status\non={slow}\noff={ctl} off\n')
        before = resource.getrusage(resource.RUSAGE_CHILDREN)
        out = self.run_ui(UI_FLIP='Service')
        after = resource.getrusage(resource.RUSAGE_CHILDREN)
        self.assertEqual(out['state'], 'Service [Mess_On/Mess_Off]=on')
        self.assertLess((after.ru_utime + after.ru_stime) - (before.ru_utime + before.ru_stime), 1.0)

    def test_change_past_its_deadline_is_killed_with_its_group(self):
        ctl, _ = self.switch()
        pidfile = self.root / 'state/stuck.pid'
        stuck = self.command('stuck', f'sleep 60 &\necho $! >{pidfile}\nwait\n')
        self.entry('opt', 'svc.conf', f'type=toggle\npage=P\nlabel=Service\nstatus={ctl} status\non={stuck}\noff={ctl} off\n')
        began = time.monotonic()
        out = self.run_ui(UI_FLIP='Service')
        self.assertLess(time.monotonic() - began, 15)
        self.assertEqual(out['errors'], '1')
        time.sleep(0.5)
        with self.assertRaises(ProcessLookupError):
            os.kill(int(pidfile.read_text()), 0)

    def test_commands_work_when_settings_ignores_sigchld(self):
        ctl, _ = self.switch()
        self.ssh_entry(ctl)
        out = self.run_ui(UI_FLIP='SSH', ignore_sigchld=True)
        self.assertEqual(out['state'], 'SSH [Mess_On/Mess_Off]=on')
        self.assertEqual(out['errors'], '0')

    def test_commands_get_no_open_files_of_settings(self):
        ctl, state = self.switch()
        fds = self.root / 'state/fds'
        on = self.command('on', f'ls /proc/$$/fd >{fds}\necho on >{state}\n')
        self.entry('opt', 'svc.conf', f'type=toggle\npage=P\nlabel=Service\nstatus={ctl} status\non={on}\noff={ctl} off\n')
        self.run_ui(UI_FLIP='Service', UI_EXTRA_FD=str(self.root / 'state/extra-fd'))
        extra = {int(n) for n in fds.read_text().split()} - {0, 1, 2}
        self.assertNotIn(int((self.root / 'state/extra-fd').read_text()), extra)

    def test_utf8_error_text_is_kept(self):
        ctl, _ = self.switch(change_exit=1, message='Profil en lecture seule é')
        self.ssh_entry(ctl)
        self.assertEqual(self.run_ui(UI_FLIP='SSH')['last_error'], 'Profil en lecture seule é')

    def test_a_writable_registry_directory_is_ignored(self):
        ctl, _ = self.switch()
        self.ssh_entry(ctl)
        (self.root / 'opt').chmod(0o777)
        self.assertEqual(self.run_ui()['root'], 'Language|Speech|Mess_Close')

    def test_a_program_others_can_write_is_not_run(self):
        ctl, _ = self.switch()
        Path(ctl).chmod(0o777)
        self.ssh_entry(ctl)
        self.assertEqual(self.run_ui()['root'], 'Language|Speech|Mess_Close')

    def test_a_fifo_entry_does_not_stall_settings(self):
        os.mkfifo(self.root / 'opt/stall.conf', 0o644)
        self.assertEqual(self.run_ui()['root'], 'Language|Speech|Mess_Close')

    def test_a_symlinked_etc_entry_still_hides_its_opt_entry(self):
        ctl, _ = self.switch()
        self.ssh_entry(ctl)
        target = self.ssh_entry(ctl, where='state', name='real.conf')
        (self.root / 'etc/ssh.conf').symlink_to(target)
        self.assertEqual(self.run_ui()['root'], 'Language|Speech|Mess_Close')

    def test_plugin_in_a_writable_directory_is_not_loaded(self):
        shared = self.plugins / 'shared'
        shared.mkdir(exist_ok=True)
        shared.chmod(0o777)
        self.addCleanup(shutil.rmtree, shared, True)
        shutil.copy(self.plugins / 'test-plugin.so', shared / 'p.so')
        self.entry('opt', 'plugin.conf', f'type=plugin\nlibrary={shared}/p.so\n')
        self.run_ui()
        self.assertFalse(self.plugin_log.exists())

    def test_plugin_through_a_symlinked_private_directory_is_loaded(self):
        real = self.plugins / 'real'
        real.mkdir(exist_ok=True)
        self.addCleanup(shutil.rmtree, real, True)
        shutil.copy(self.plugins / 'test-plugin.so', real / 'p.so')
        link = self.plugins / 'link'
        link.symlink_to(real)
        self.addCleanup(link.unlink)
        self.entry('opt', 'plugin.conf', f'type=plugin\nlibrary={link}/p.so\n')
        self.run_ui()
        self.assertIn('created root', self.plugin_log.read_text())

    def test_plugin_tables_smaller_than_abi_1_or_of_another_abi_are_refused(self):
        self.entry('opt', 'plugin.conf', f'type=plugin\nlibrary={self.plugins}/test-plugin.so\n')
        for env in ({'UI_PLUGIN_SIZE': '8'}, {'UI_PLUGIN_ABI': '2'}):
            with self.subTest(**env):
                if self.plugin_log.exists():
                    self.plugin_log.unlink()
                self.run_ui(**env)
                self.assertEqual(self.plugin_log.read_text().splitlines()[1:], [])

    def test_a_longer_plugin_table_is_accepted(self):
        self.entry('opt', 'plugin.conf', f'type=plugin\nlibrary={self.plugins}/test-plugin.so\n')
        self.run_ui(UI_PLUGIN_SIZE='4096')
        self.assertIn('created root', self.plugin_log.read_text())

    def test_unknown_keys_in_a_plugin_entry_are_refused(self):
        self.entry('opt', 'plugin.conf', f'type=plugin\nlibrary={self.plugins}/test-plugin.so\ncolour=red\n')
        self.run_ui()
        self.assertFalse(self.plugin_log.exists())

    def test_debug_trace_records_pages_and_shows(self):
        ctl, _ = self.switch()
        self.ssh_entry(ctl)
        (self.root / 'state/debug').touch()
        self.run_ui()
        trace = (self.root / 'state/trace').read_text()
        self.assertIn('"Setting container" parent (nil)', trace)
        self.assertIn('append to', trace)


class SettingsHost31(SettingsHost):
    toolkit31 = True


if __name__ == '__main__':
    unittest.main()
