"""Exercise the real ARM linker's pre/post glibc-2.34 provider binding."""
import importlib.util
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location('abi', ROOT / 'build/check-target-abi.py')
abi = importlib.util.module_from_spec(spec)
spec.loader.exec_module(abi)

@unittest.skipUnless(shutil.which('arm-linux-gnueabihf-gcc'), 'ARM cross compiler required')
class TargetImports(unittest.TestCase):
    def build(self, directory, imports=False):
        directory = Path(directory)
        source = directory / 'test.c'
        source.write_text('extern char *old_error(void);\n'
                          '__asm__(".symver old_error,dlerror@GLIBC_2.4");\n'
                          'char *test(void) { return old_error(); }\n')
        flags = []
        if imports:
            subprocess.run(['python3', str(ROOT / 'build/target-imports.py'), str(directory / 'imports')], check=True)
            flags = ['-L' + str(directory / 'imports')]
        output = directory / 'test.so'
        subprocess.run(['arm-linux-gnueabihf-gcc', '-shared', '-fPIC', str(source), *flags,
                        '-Wl,--no-as-needed', '-l:libdl.so.2', '-o', str(output)], check=True)
        return output.read_bytes()

    def test_merged_libc_provider_is_rejected_even_with_old_version(self):
        with tempfile.TemporaryDirectory() as directory:
            with self.assertRaisesRegex(ValueError, 'dlerror.*libdl'):
                abi.inspect_abi(self.build(directory))

    def test_import_library_binds_to_real_target_soname(self):
        with tempfile.TemporaryDirectory() as directory:
            record = abi.inspect_abi(self.build(directory, imports=True))
            self.assertIn('libdl.so.2', record['version_needs'])
            self.assertEqual(record['symbol_imports']['dlerror']['provider'], 'libdl.so.2')

    def test_boot_hook_does_not_wrap_stock_apps_when_loader_rejects_library(self):
        with tempfile.TemporaryDirectory() as directory:
            work = Path(directory)
            source = work / 'broken.c'
            source.write_text('extern void absent(void); void test(void) { absent(); }')
            library = work / 'broken.so'
            subprocess.run(['gcc', '-shared', '-fPIC', str(source), '-o', str(library)], check=True)
            script = (ROOT / 'packages/menuext/package/boot-hook').read_text()
            gate = work / 'allowed.sh'
            gate.write_text('bread_boot_allowed() { return 0; }\n')
            script = script.replace('/usr/lib/bread-boot/allowed.sh', str(gate))
            script = script.replace('/opt/lib/bread-menuext/bread-menuext.so', str(library))
            script = script.replace('/opt', str(work / 'opt')).replace('/run/bread-menuext', str(work / 'run'))
            hook = work / 'hook'
            hook.write_text(script)
            subprocess.run(['sh', str(hook), 'start'], check=True, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
            self.assertFalse((work / 'run').exists(), 'incompatible library must be rejected before installing wrappers')
            library.write_bytes(b'not an ELF library')
            subprocess.run(['sh', str(hook), 'start'], check=True, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
            self.assertFalse((work / 'run').exists(), 'ignored preload must not authorize wrappers')
