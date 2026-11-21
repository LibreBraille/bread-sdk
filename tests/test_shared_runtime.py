"""Frozen source dependency and real shared SDK consumer integration."""
import importlib.util
import gzip
import hashlib
import io
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import tarfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
DEPENDENCY = ROOT / 'runtime'


def load(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    # Importing a frozen dependency must not add bytecode to its source ledger.
    previous = sys.dont_write_bytecode
    sys.dont_write_bytecode = True
    try:
        spec.loader.exec_module(module)
    finally:
        sys.dont_write_bytecode = previous
    return module


class LockedDependency(unittest.TestCase):
    def test_refresh_is_deterministic_and_uses_lf_source_and_lock_bytes(self):
        importer = load('bread_source_deterministic', ROOT / 'build/bread-source.py')
        self.assertNotIn(b'\r', (DEPENDENCY / 'source-lock.json').read_bytes())
        with tempfile.TemporaryDirectory() as temporary:
            destination = Path(temporary) / 'dependency'
            importer.refresh(DEPENDENCY, destination)
            first = {p.relative_to(destination): p.read_bytes()
                     for p in destination.rglob('*') if p.is_file()}
            importer.refresh(DEPENDENCY, destination)
            self.assertEqual(first, {p.relative_to(destination): p.read_bytes()
                                     for p in destination.rglob('*') if p.is_file()})
            self.assertEqual((destination / 'source-lock.json').read_bytes(),
                             (DEPENDENCY / 'source-lock.json').read_bytes())

    @unittest.skipUnless(os.name == 'posix', 'requires POSIX symlink fixtures')
    def test_refresh_rejects_symlinked_destination_and_children_before_deletion(self):
        importer = load('bread_source_symlink', ROOT / 'build/bread-source.py')
        with tempfile.TemporaryDirectory() as temporary:
            directory = Path(temporary)
            outside = directory / 'unrelated'
            outside.mkdir()
            sentinel = outside / 'keep.txt'
            sentinel.write_text('preserve')
            destination = directory / 'dependency'
            destination.symlink_to(outside, target_is_directory=True)
            with self.assertRaisesRegex(ValueError, 'symlink'):
                importer.refresh(DEPENDENCY, destination)
            self.assertEqual(sentinel.read_text(), 'preserve')
            with self.assertRaisesRegex(ValueError, 'symlink'):
                importer.refresh(DEPENDENCY, destination / 'nested')
            self.assertEqual(sentinel.read_text(), 'preserve')
            destination.unlink()
            destination.mkdir()
            (destination / 'source').symlink_to(outside, target_is_directory=True)
            with self.assertRaisesRegex(ValueError, 'symlink'):
                importer.refresh(DEPENDENCY, destination)
            self.assertEqual(sentinel.read_text(), 'preserve')

    def test_source_lock_rejects_modified_added_and_missing_files(self):
        self.assertTrue((DEPENDENCY / 'source-lock.json').is_file(), 'shared source dependency is missing')
        importer = load('bread_source', ROOT / 'build/bread-source.py')
        with tempfile.TemporaryDirectory() as temporary:
            target = Path(temporary) / 'dependency'
            shutil.copytree(DEPENDENCY, target)
            importer.verify(target)
            source = target / 'bread-app-runtime/source/app.c'
            original = source.read_bytes()
            source.write_bytes(original + b'\n/* tampered */\n')
            with self.assertRaisesRegex(ValueError, 'source lock'):
                importer.verify(target)
            source.write_bytes(original)
            extra = target / 'bread-app-runtime/source/unknown.c'
            extra.write_text('unexpected')
            with self.assertRaisesRegex(ValueError, 'source lock'):
                importer.verify(target)
            extra.unlink()
            source.unlink()
            with self.assertRaisesRegex(ValueError, 'source lock'):
                importer.verify(target)

    def test_native_inventory_includes_entire_locked_dependency_and_outputs(self):
        native = load('shared_inputs', ROOT / 'build/native-inputs.py')
        inputs = native.collect_inputs('native')
        self.assertIn('runtime/source-lock.json', inputs)
        for path in DEPENDENCY.rglob('*'):
            if path.is_file():
                self.assertIn(path.relative_to(ROOT).as_posix(), inputs)
        self.assertTrue({'development-tools', 'libbread-app.so', 'bread-app-run',
                         'bread-app-runtime.ipk'} <= set(native.OUTPUTS['native']))


@unittest.skipUnless(all(shutil.which(name) for name in ('gcc', 'g++', 'pkg-config', 'readelf')),
                     'requires Linux C/C++/D-Bus header toolchain and readelf')
class SharedConsumer(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        if not (DEPENDENCY / 'source-lock.json').is_file():
            raise AssertionError('shared source dependency is missing')
        if subprocess.run(['pkg-config', '--exists', 'dbus-1'], check=False).returncode:
            raise unittest.SkipTest('host D-Bus development headers unavailable')
        cls.temporary = tempfile.TemporaryDirectory()
        cls.addClassCleanup(cls.temporary.cleanup)
        cls.output = Path(cls.temporary.name)
        cls.gate_hook = cls.output / 'selector-hook'
        cls.gate_coordinator = cls.output / 'boot-coordinator'
        sdk = DEPENDENCY / 'bread-app-runtime/source'
        shell = ROOT / 'apps/braille-shell'
        adapter = DEPENDENCY / 'braille-shell/source'
        vendor = shell / 'vendor/libvterm-0.3.3'
        flags = ['-std=gnu11', '-O2', '-Wall', '-Wextra', '-Werror', '-fPIC',
                 '-DBRAILLE_SHELL_PLATFORM_TEST', '-I' + str(sdk), '-I' + str(adapter),
                 '-I' + str(vendor / 'include'), '-I' + str(vendor / 'src')]
        objects = []
        for name in ('app', 'view', 'translation'):
            obj = cls.output / (name + '.o')
            dbus = subprocess.check_output(['pkg-config', '--cflags', 'dbus-1'], text=True).split()
            subprocess.run(['gcc', *flags, *dbus, '-c', str(sdk / (name + '.c')), '-o', str(obj)], check=True)
            objects.append(str(obj))
        subprocess.run(['g++', '-std=c++17', '-O2', '-Wall', '-Wextra', '-Werror', '-fPIC', '-fno-rtti',
                        '-DBREAD_BOOT_HOOK="' + str(cls.gate_hook) + '"',
                        '-DBREAD_BOOT_COORDINATOR="' + str(cls.gate_coordinator) + '"',
                        '-shared', str(sdk / 'native_runtime.cpp'), str(sdk / 'native_keys.cpp'),
                        *objects, '-ldl', '-pthread', '-Wl,-soname,libbread-app.so',
                        '-o', str(cls.output / 'libbread-app.so')], check=True)
        vterm = cls.output / 'vterm.o'
        subprocess.run(['gcc', '-std=c99', '-O2', '-w', '-I' + str(vendor / 'include'),
                        '-I' + str(vendor / 'src'), '-r', *map(str, sorted((vendor / 'src').glob('*.c'))),
                        '-o', str(vterm)], check=True)
        sources = [str(adapter / (name + '.c')) for name in ('sdk', 'input', 'session')] + [str(vterm)]
        cls.environment = dict(os.environ, LD_LIBRARY_PATH=str(cls.output))
        cls.binaries = {}
        flags.append('-I' + str(DEPENDENCY / 'ssh-unlock/native'))
        for name, source, linked in (
            ('consumer', ROOT / 'apps/development-tools/development-tools.c', True),
            ('shell', ROOT / 'packages/braille-shell/source/main.c', True),
            ('semantics', DEPENDENCY / 'ssh-unlock/native/test-sdk-toggle.c', False),
            ('shell-semantics', ROOT / 'packages/braille-shell/tests/test-app.c', False),
            ('pty', DEPENDENCY / 'ssh-unlock/native/test-sdk-shell.c', True),
        ):
            binary = cls.output / name
            linkage = ['-L' + str(cls.output), '-lbread-app', '-ldl'] if linked else []
            variant = ['-DBREAD_TOOLS_CONSUMER_SOURCE="' + str(ROOT / 'apps/development-tools/development-tools.c') + '"'] if name == 'semantics' else []
            # Development Tools no longer contains the shell; only the shell consumers link it.
            shell_sources = [] if name in ('consumer', 'semantics') else sources
            subprocess.run(['gcc', *flags, *variant, str(source), *shell_sources, *linkage, '-o', str(binary)], check=True)
            cls.binaries[name] = binary

    def run_fixture(self, name, *arguments):
        result = subprocess.run([str(self.binaries[name]), *arguments], env=self.environment,
                                capture_output=True, text=True, timeout=30)
        self.assertEqual(result.returncode, 0, result.stderr)
        return result.stdout

    def test_real_sdk_linked_shell_license_and_self_test(self):
        for name in ('consumer', 'shell'):
            needed = subprocess.check_output(['readelf', '-d', str(self.binaries[name])], text=True)
            self.assertIn('libbread-app.so', needed)
        license_text = self.run_fixture('shell', '--license')
        self.assertIn('Permission is hereby granted', license_text)
        self.assertIn('libvterm 0.3.3', license_text)
        self.run_fixture('shell', '--shell-self-test')
        self.assertEqual(self.run_fixture('shell', '--sdk-abi').strip(), '2')

    def test_development_tools_no_longer_contains_the_shell(self):
        # Only the shell consumer links the terminal engine and PTY session code.
        tools = subprocess.check_output(['nm', str(self.binaries['consumer'])], text=True)
        shell = subprocess.check_output(['nm', str(self.binaries['shell'])], text=True)
        for name in ('bread_shell_new', 'shell_start', 'vterm_new'):
            self.assertNotIn(name, tools)
            self.assertIn(name, shell)
        self.assertIn('bread_app_focus', tools)

    def test_braille_shell_application_focus_back_and_exit(self):
        self.assertIn('tests passed', self.run_fixture('shell-semantics'))

    def test_loaded_sdk_abi_check_needs_no_firmware_framework(self):
        self.assertEqual(self.run_fixture('consumer', '--sdk-abi').strip(), '2')

    def test_sdk_abi_query_remains_available_with_installed_denied_selector(self):
        self.gate_hook.write_text('installed selector\n')
        try:
            self.assertFalse(self.gate_coordinator.exists())
            self.assertEqual(self.run_fixture('consumer', '--sdk-abi').strip(), '2')
        finally:
            self.gate_hook.unlink()

    def test_sdk_profile_diagnostic_fails_before_native_initialization_on_unsupported_host(self):
        result = subprocess.run([str(self.binaries['consumer']), '--sdk-profile'], env=self.environment,
                                capture_output=True, text=True, timeout=10)
        self.assertEqual(result.returncode, 3)
        self.assertIn('unrecognized native library profile', result.stderr)
        self.assertNotIn('native host:', result.stderr)

    def test_missing_shared_sdk_prevents_consumer_even_for_abi_query(self):
        library = self.output / 'libbread-app.so'
        backup = self.output / 'libbread-app.so.saved'
        library.rename(backup)
        try:
            result = subprocess.run([str(self.binaries['consumer']), '--sdk-abi'], env=self.environment,
                                    capture_output=True, text=True, timeout=10)
            self.assertNotEqual(result.returncode, 0)
            self.assertIn('libbread-app.so', result.stderr)
        finally:
            backup.rename(library)

    def test_controller_focus_frame_gates_and_deferred_close(self):
        output = self.run_fixture('semantics')
        self.assertIn('tests passed', output)
        self.assertIn('identity: development_tools|com.humanware.app.development_tools|/usr/sbin/ssh-control|'
                      'ssh-control|/run/development-tools.log|/run/development-tools.pid|/etc/ssh-unlock-activity', output)

    def test_sdk_abi_mismatch_reports_loaded_abi_and_refuses_start(self):
        stub = self.output / 'abi3.so'
        subprocess.run(['gcc', '-shared', '-fPIC', '-x', 'c', '-', '-o', str(stub)],
                       input='unsigned bread_app_abi_version(void) { return 3; }', text=True, check=True)
        result = subprocess.run([str(self.binaries['consumer']), '--sdk-abi'],
                                env=dict(self.environment, LD_PRELOAD=str(stub)),
                                capture_output=True, text=True, timeout=10)
        self.assertEqual(result.returncode, 3, result.stderr)
        self.assertEqual(result.stdout.strip(), '3')

    def test_terminal_pty_batch_cursor_review_and_back_at_20_and_40_cells(self):
        for width in ('20', '40'):
            with self.subTest(width=width):
                self.assertIn('tests passed', self.run_fixture('pty', width))


class SharedAbiPolicy(unittest.TestCase):
    def test_separate_shared_library_and_consumer_policies(self):
        abi = load('shared_abi', ROOT / 'build/check-target-abi.py')
        library = {'interpreter': None,
                   'needed': ['ld-linux-armhf.so.3', 'libc.so.6', 'libdl.so.2', 'libgcc_s.so.1', 'libpthread.so.0', 'libstdc++.so.6'],
                   'versions': ['GLIBC_2.4', 'GLIBCXX_3.4.21', 'CXXABI_1.3.8', 'GCC_3.5']}
        library.update(elf_type='ET_DYN', soname='libbread-app.so', runpath='/opt/lib/bread-app-runtime',
                       rpath=None, version_needs={'libc.so.6': ['GLIBC_2.4'],
                       'libstdc++.so.6': ['GLIBCXX_3.4.21', 'CXXABI_1.3.8'], 'libgcc_s.so.1': ['GCC_3.5']})
        abi.validate_abi(library, policy='library')
        executable = {'interpreter': '/lib/ld-linux-armhf.so.3',
                      'needed': ['libbread-app.so', 'libc.so.6', 'libdl.so.2'], 'versions': ['GLIBC_2.4']}
        executable.update(elf_type='ET_EXEC', soname=None, runpath='/opt/lib/bread-app-runtime',
                          rpath=None, version_needs={'libc.so.6': ['GLIBC_2.4']})
        abi.validate_abi(executable, policy='consumer')
        for name in ('GLIBC_2.34', 'GLIBCXX_3.4.30', 'CXXABI_1.3.15', 'GCC_99.0', 'UNKNOWN_1.0'):
            with self.subTest(version=name), self.assertRaises(ValueError):
                abi.validate_abi(dict(library, versions=[name]), policy='library')
        for wrong in (dict(library, interpreter='/lib/ld-linux-armhf.so.3'),
                      dict(library, needed=library['needed'] + ['vendor.so'])):
            with self.assertRaises(ValueError):
                abi.validate_abi(wrong, policy='library')
        with self.assertRaises(ValueError):
            abi.validate_abi(executable)

    def test_inspection_rejects_arm_soft_float(self):
        from test_payload_provenance import DynamicAbiEvidence
        import struct
        abi = load('shared_float_abi', ROOT / 'build/check-target-abi.py')
        binary = bytearray(DynamicAbiEvidence.binary())
        struct.pack_into('<I', binary, 36, 0x5000200)
        with self.assertRaisesRegex(ValueError, 'hard-float'):
            abi.inspect_abi(bytes(binary))


@unittest.skipUnless((ROOT / 'dist/payload/native-manifest.json').is_file(), 'build native outputs first')
class BuiltSharedArtifacts(unittest.TestCase):
    def test_arm_sdk_consumer_package_and_manifest_match_exact_outputs(self):
        payload = ROOT / 'dist/payload'
        native = load('built_shared_inputs', ROOT / 'build/native-inputs.py')
        abi = load('built_shared_abi', ROOT / 'build/check-target-abi.py')
        manifest = json.loads((payload / 'native-manifest.json').read_text())
        native.verify_inputs('native', manifest['inputs'])
        self.assertEqual(set(manifest['files']), set(native.OUTPUTS['native']))
        for name in native.OUTPUTS['native']:
            self.assertEqual(hashlib.sha256((payload / name).read_bytes()).hexdigest(),
                             manifest['files'][name]['sha256'])
        for name, policy in (('libbread-app.so', 'library'), ('development-tools', 'consumer')):
            evidence = abi.inspect_abi((payload / name).read_bytes())
            abi.validate_abi(evidence, policy=policy)
            self.assertEqual(manifest['files'][name]['abi'], evidence)
            self.assertEqual(manifest['files'][name]['abi_policy'], policy)
            if shutil.which('readelf'):
                dynamic = subprocess.check_output(['readelf', '-d', str(payload / name)], text=True)
                self.assertIn('/opt/lib/bread-app-runtime', dynamic)
        consumer = (payload / 'development-tools').read_bytes()
        for identity in (b'com.humanware.app.development_tools', b'/run/development-tools.pid',
                         b'/run/development-tools.log', b'/usr/sbin/ssh-control'):
            self.assertIn(identity, consumer)
        with tarfile.open(payload / 'bread-app-runtime.ipk', 'r:gz') as package:
            with tarfile.open(fileobj=io.BytesIO(package.extractfile('./data.tar.gz').read()), mode='r:gz') as data:
                members = {m.name.removeprefix('./'): data.extractfile(m).read()
                           for m in data.getmembers() if m.isfile()}
        self.assertEqual(members, {'opt/lib/bread-app-runtime/libbread-app.so': (payload / 'libbread-app.so').read_bytes(),
                                   'opt/bin/bread-app-run': (payload / 'bread-app-run').read_bytes()})
        with tempfile.TemporaryDirectory() as temporary:
            rebuilt = Path(temporary) / 'runtime.ipk'
            subprocess.run([sys.executable, '-I',
                            str(DEPENDENCY / 'bread-app-runtime/package_runtime.py'),
                            '--library', str(payload / 'libbread-app.so'), '--output', str(rebuilt)],
                           check=True, capture_output=True)
            def contents(path):
                with tarfile.open(path, 'r:gz') as package:
                    result = []
                    for member in package.getmembers():
                        data = package.extractfile(member).read()
                        if member.name.endswith('.tar.gz'):
                            data = gzip.decompress(data)
                        result.append((member.name, member.mode, member.uid, member.gid,
                                       member.uname, member.gname, member.mtime,
                                       member.type, member.linkname, data))
                    return result

            self.assertEqual(contents(rebuilt), contents(payload / 'bread-app-runtime.ipk'))


if __name__ == '__main__':
    unittest.main()
