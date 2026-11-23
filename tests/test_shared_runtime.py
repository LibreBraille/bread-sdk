"""Shared SDK ABI policy and the built runtime library and package."""
import importlib.util
import gzip
import io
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
        from abi_fixtures import DynamicAbiEvidence
        import struct
        abi = load('shared_float_abi', ROOT / 'build/check-target-abi.py')
        binary = bytearray(DynamicAbiEvidence.binary())
        struct.pack_into('<I', binary, 36, 0x5000200)
        with self.assertRaisesRegex(ValueError, 'hard-float'):
            abi.inspect_abi(bytes(binary))


@unittest.skipUnless((ROOT / 'dist/libbread-app.so').is_file(), 'run make first')
class BuiltSharedArtifacts(unittest.TestCase):
    def test_arm_sdk_library_and_package_match_exact_outputs(self):
        payload = ROOT / 'dist'
        abi = load('built_shared_abi', ROOT / 'build/check-target-abi.py')
        evidence = abi.inspect_abi((payload / 'libbread-app.so').read_bytes())
        abi.validate_abi(evidence, policy='library')
        if shutil.which('readelf'):
            dynamic = subprocess.check_output(['readelf', '-d', str(payload / 'libbread-app.so')], text=True)
            self.assertIn('/opt/lib/bread-app-runtime', dynamic)
        version = load('built_runtime_version', DEPENDENCY / 'package_runtime.py').VERSION
        package_path = payload / f'bread-app-runtime_{version}_armv7-3.2.ipk'
        with tarfile.open(package_path, 'r:gz') as package:
            with tarfile.open(fileobj=io.BytesIO(package.extractfile('./data.tar.gz').read()), mode='r:gz') as data:
                members = {m.name.removeprefix('./'): data.extractfile(m).read()
                           for m in data.getmembers() if m.isfile()}
        launcher = (DEPENDENCY / 'source/bread-app-run').read_bytes().replace(b'\r\n', b'\n')
        self.assertEqual(members, {'opt/lib/bread-app-runtime/libbread-app.so': (payload / 'libbread-app.so').read_bytes(),
                                   'opt/bin/bread-app-run': launcher})
        with tempfile.TemporaryDirectory() as temporary:
            rebuilt = Path(temporary) / 'runtime.ipk'
            subprocess.run([sys.executable, '-I',
                            str(DEPENDENCY / 'package_runtime.py'),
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

            self.assertEqual(contents(rebuilt), contents(package_path))


if __name__ == '__main__':
    unittest.main()
