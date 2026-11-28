"""The file helpers and the file picker (picker.c, through app.c) over a fake native runtime.

tests/app-picker-test.c compiles the real app.c, with picker.c built with BREAD_PICKER_TESTING,
over fake brt_* calls and a fake platform over a real temporary directory tree. picker.c's own
rules stand in for the firmware's, and a fake translator gives the English texts of the
firmware's message ids. Native calls the cases never reach are left unresolved and abort."""
from pathlib import Path
import os
import shutil
import subprocess
import tempfile
import unittest

import sanitizers

ROOT = Path(__file__).resolve().parents[1]


@unittest.skipUnless(os.name == 'posix' and shutil.which('gcc') and shutil.which('nm'), 'requires Linux C toolchain')
class AppPicker(unittest.TestCase):
    def test_file_helpers_and_picker(self):
        sdk = ROOT / 'runtime/source'
        with tempfile.TemporaryDirectory() as temporary:
            temporary = Path(temporary)
            flags = ['-std=gnu11', '-Wall', '-Wextra', '-Werror', *sanitizers.flags(), '-I' + str(sdk),
                     '-DBREAD_PICKER_TESTING']
            binary = temporary / 'picker-test'
            objects = [temporary / 'picker-test.o', temporary / 'picker.o']
            subprocess.run(['gcc', *flags, '-c', str(ROOT / 'tests/app-picker-test.c'), '-o', str(objects[0])],
                           check=True)
            subprocess.run(['gcc', *flags, '-c', str(sdk / 'picker.c'), '-o', str(objects[1])], check=True)
            undefined, defined = set(), set()
            for path in objects:
                undefined |= set(subprocess.run(['nm', '-u', str(path)], capture_output=True, text=True,
                                                check=True).stdout.split())
                defined |= {line.split()[-1] for line in subprocess.run(
                    ['nm', '--defined-only', str(path)], capture_output=True, text=True,
                    check=True).stdout.splitlines() if line.strip()}
            stubs = temporary / 'stubs.c'
            stubs.write_text('#include <stdlib.h>\n' + ''.join(
                f'void {name}(void) {{ abort(); }}\n' for name in sorted(undefined - defined)
                if name.startswith(('brt_', 'bread_view_', 'bread_text_', 'bread_translation_', 'bread_device_'))))
            subprocess.run(['gcc', *sanitizers.flags(), *map(str, objects), str(stubs), '-o', str(binary)],
                           check=True)
            tree = temporary / 'tree'
            tree.mkdir()
            result = subprocess.run([str(binary), str(tree)], capture_output=True, text=True, errors='replace', timeout=600,
                                    env=sanitizers.ENVIRONMENT)
            self.assertEqual(result.returncode, 0, result.stderr[-4000:])
            self.assertIn('app picker tests passed', result.stdout)


if __name__ == '__main__':
    unittest.main()
