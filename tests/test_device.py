"""Device facts and the encodings list (device.c): bread_app_device and bread_app_encodings.

tests/device-test.c runs device.c over a fake firmware (model name, system language, its own
encodings lists and message catalog) under the sanitizers."""
from pathlib import Path
import os
import shutil
import subprocess
import tempfile
import unittest

import sanitizers

ROOT = Path(__file__).resolve().parents[1]


@unittest.skipUnless(os.name == 'posix' and shutil.which('gcc'), 'requires Linux C toolchain')
class Device(unittest.TestCase):
    def test_device_and_encodings(self):
        sdk = ROOT / 'runtime/source'
        with tempfile.TemporaryDirectory() as temporary:
            binary = Path(temporary) / 'device-test'
            subprocess.run(['gcc', '-std=gnu11', '-Wall', '-Wextra', '-Werror', *sanitizers.flags(), '-I' + str(sdk),
                            str(ROOT / 'tests/device-test.c'), str(sdk / 'device.c'), '-o', str(binary)], check=True)
            result = subprocess.run([str(binary), temporary], capture_output=True, text=True, timeout=120,
                                    env=sanitizers.ENVIRONMENT)
        self.assertEqual(result.returncode, 0, result.stderr[-4000:])
        self.assertIn('device tests passed', result.stderr)


if __name__ == '__main__':
    unittest.main()
