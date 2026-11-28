"""Deployment metadata and version providers are part of the shared ABI contract."""
import shutil
import struct
import subprocess
import unittest
from test_shared_runtime import ROOT, load

DOCUMENT_CALLS = ('brt_create_doc', 'bread_app_doc', 'brt_doc_set_text', 'brt_doc_text', 'bread_app_doc_set_text',
                  'bread_app_doc_text', 'brt_doc_state', 'brt_doc_set_cursor', 'brt_doc_select', 'bread_app_doc_state',
                  'bread_app_doc_set_cursor', 'bread_app_doc_select', 'brt_doc_replace', 'brt_doc_set_changed',
                  'brt_doc_set_flags', 'brt_doc_command', 'bread_app_doc_replace', 'bread_app_doc_set_changed',
                  'bread_app_doc_set_flags', 'bread_app_doc_command', 'brt_doc_brf', 'brt_doc_paginate',
                  'bread_app_doc_brf', 'bread_app_doc_paginate', 'brt_doc_position', 'bread_app_doc_position', 'brt_doc_bookmark', 'brt_doc_bookmark_go', 'brt_doc_bookmark_remove',
                  'brt_doc_bookmarks', 'brt_doc_set_bookmarks', 'bread_app_doc_bookmark', 'bread_app_doc_bookmark_go',
                  'bread_app_doc_bookmark_remove', 'bread_app_doc_bookmarks', 'bread_app_doc_set_bookmarks', 'brt_doc_filter',
                  'bread_app_doc_filter', 'brt_perkins', 'bread_app_perkins')


def valid_library():
    return {'elf_type': 'ET_DYN', 'interpreter': None, 'soname': 'libbread-app.so',
            'runpath': '/opt/lib/bread-app-runtime', 'rpath': None,
            'needed': ['ld-linux-armhf.so.3', 'libc.so.6', 'libdl.so.2', 'libgcc_s.so.1', 'libpthread.so.0', 'libstdc++.so.6'],
            'versions': ['GLIBC_2.4', 'GLIBCXX_3.4.21', 'CXXABI_1.3.8', 'GCC_3.5'],
            'version_needs': {'libc.so.6': ['GLIBC_2.4'], 'libstdc++.so.6': ['GLIBCXX_3.4.21', 'CXXABI_1.3.8'],
                              'libgcc_s.so.1': ['GCC_3.5']}}


class RuntimeAbi(unittest.TestCase):
    def test_rejects_non_executable_non_shared_elf_types(self):
        from abi_fixtures import DynamicAbiEvidence
        for elf_type in (0, 1, 4, 0xffff):
            data = bytearray(DynamicAbiEvidence.binary())
            struct.pack_into('<H', data, 16, elf_type)
            with self.subTest(elf_type=elf_type), self.assertRaisesRegex(ValueError, 'ELF type'):
                self.abi.inspect_abi(bytes(data))
    def setUp(self):
        self.abi = load('strict_runtime_abi', ROOT / 'build/check-target-abi.py')

    def test_library_type_soname_runpath_and_provider_are_enforced(self):
        self.abi.validate_abi(valid_library(), policy='library')
        for field, wrong in (('elf_type', 'ET_EXEC'), ('soname', 'other.so'),
                             ('runpath', '/opt/lib/bread-app-runtime:/tmp'),
                             ('rpath', '/opt/lib/bread-app-runtime')):
            with self.subTest(field=field), self.assertRaises(ValueError):
                self.abi.validate_abi(dict(valid_library(), **{field: wrong}), policy='library')
        wrong = valid_library()
        wrong['version_needs']['libc.so.6'].append('GLIBCXX_3.4.21')
        with self.assertRaisesRegex(ValueError, 'provider'):
            self.abi.validate_abi(wrong, policy='library')
        wrong = valid_library()
        wrong['version_needs']['unknown.so'] = ['GLIBC_2.4']
        with self.assertRaises(ValueError):
            self.abi.validate_abi(wrong, policy='library')

    def test_consumer_requires_exec_type_and_deployment_path(self):
        consumer = {'elf_type': 'ET_EXEC', 'interpreter': '/lib/ld-linux-armhf.so.3',
                    'soname': None, 'runpath': '/opt/lib/bread-app-runtime', 'rpath': None,
                    'needed': ['libbread-app.so', 'libc.so.6', 'libdl.so.2'],
                    'versions': ['GLIBC_2.4'], 'version_needs': {'libc.so.6': ['GLIBC_2.4']}}
        self.abi.validate_abi(consumer, policy='consumer')
        for field, wrong in (('elf_type', 'ET_DYN'), ('soname', 'consumer'), ('runpath', None), ('rpath', '/opt/lib')):
            with self.subTest(field=field), self.assertRaises(ValueError):
                self.abi.validate_abi(dict(consumer, **{field: wrong}), policy='consumer')

    def test_library_rejects_threading_dependency_deferred_until_dlopen(self):
        library = valid_library()
        library['needed'].remove('libpthread.so.0')
        with self.assertRaisesRegex(ValueError, 'dynamic libraries'):
            self.abi.validate_abi(library, policy='library')

    def test_real_elf_inspection_records_deployment_and_provider_metadata(self):
        binary = ROOT / 'dist/libbread-app.so'
        if not binary.is_file():
            self.skipTest('build native outputs first')
        record = self.abi.inspect_abi(binary.read_bytes())
        self.assertEqual(record['elf_type'], 'ET_DYN')
        self.assertEqual(record['soname'], 'libbread-app.so')
        self.assertEqual(record['runpath'], '/opt/lib/bread-app-runtime')
        self.assertIsNone(record['rpath'])
        self.assertIn('GLIBCXX_3.4.21', record['version_needs']['libstdc++.so.6'])

    def test_document_calls_are_exported(self):
        # bread-app-runtime 0.4-1's document calls: an app that uses them fails to link with an
        # older runtime, which lacks them. ABI 2 is append-only, so the version stays 2.
        binary = ROOT / 'dist/libbread-app.so'
        nm = shutil.which('arm-linux-gnueabihf-nm')
        if not binary.is_file() or not nm:
            self.skipTest('build native outputs first, with the ARM toolchain')
        exported = {line.split()[-1] for line in subprocess.run([nm, '-D', '--defined-only', str(binary)],
                    capture_output=True, text=True, check=True).stdout.splitlines()}
        for name in DOCUMENT_CALLS:
            with self.subTest(name=name):
                self.assertIn(name, exported)
        for name in ('bread_brf_to_cells', 'bread_cells_to_brf'):     # BRF conversion is the editor's
            with self.subTest(removed=name):
                self.assertNotIn(name, exported)
        header = (ROOT / 'runtime/source/app.h').read_text()
        self.assertIn('#define BREAD_APP_ABI_VERSION 2', header)




if __name__ == '__main__':
    unittest.main()
