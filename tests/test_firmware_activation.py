"""Recovery must leave retained packages dormant, including same-version reflashes."""
from pathlib import Path
import os
import subprocess
import tempfile
import unittest
import time

ROOT = Path(__file__).resolve().parents[1]


@unittest.skipUnless(os.name == 'posix', 'POSIX shell required')
class FirmwareActivation(unittest.TestCase):
    def test_broken_optional_audio_does_not_block_management_app(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / 'opt/bin').mkdir(parents=True)
            coordinator = root / 'coordinator'
            coordinator.write_text('#!/bin/sh\nexit 0\n')
            coordinator.chmod(0o755)
            helper = root / 'opt/bin/nls-audio'
            helper.write_text('#!/bin/sh\nexit 1\n')
            helper.chmod(0o755)
            application = root / 'application'
            application.write_text('#!/bin/sh\necho management-app-opened\n')
            application.chmod(0o755)
            launcher = root / 'launcher'
            launcher.write_text((ROOT / 'runtime/bread-app-runtime/source/bread-app-run').read_text()
                .replace('/usr/lib/bread-boot/bread-boot', str(coordinator))
                .replace('/run/bread-adapter.', str(root / 'bread-adapter.'))
                .replace('/opt/', str(root / 'opt') + '/'))
            result = subprocess.run(['sh', str(launcher), str(application)], capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertIn('management-app-opened', result.stdout)
            self.assertIn('optional nls-audio unavailable', result.stderr)
            helper.write_text('#!/bin/sh\nsleep 7; :\n')
            # Do not use capture_output: descendants may retain the test's
            # stderr. The application's own captured stdout must still finish.
            started = time.monotonic()
            result = subprocess.run(['sh', str(launcher), str(application)], stdout=subprocess.PIPE,
                                    stderr=subprocess.DEVNULL, text=True, timeout=6.5)
            self.assertLess(time.monotonic() - started, 6.5)
            self.assertEqual(result.returncode, 0)
            self.assertIn('management-app-opened', result.stdout)
            coordinator.unlink()  # Recovery erased system-side activation infrastructure.
            result = subprocess.run(['sh', str(launcher), str(application)], capture_output=True, text=True)
            self.assertNotEqual(result.returncode, 0)
            self.assertNotIn('management-app-opened', result.stdout)

    def test_activation_is_lost_with_system_partition_and_reissued_explicitly(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / 'etc/unlocker').mkdir(parents=True)
            firmware = root / 'etc/sw-versions'
            firmware.write_text('NLS_eReader 3.1.0_build4432\n')
            record = root / 'etc/unlocker/activation'
            def allowed():
                return subprocess.run(['sh', '-c', '. "$1"; bread_boot_allowed "$2"',
                    'test', str(ROOT / 'boot/allowed.sh'), str(root)]).returncode == 0
            self.assertFalse(allowed())
            record.write_bytes(firmware.read_bytes())
            self.assertTrue(allowed())
            # p7 remains intact while recovery replaces p5, even at same version.
            (root / 'retained-package').write_text('keep')
            record.unlink()
            self.assertFalse(allowed())
            self.assertTrue((root / 'retained-package').exists())
            record.write_bytes(firmware.read_bytes())
            firmware.write_text('NLS_eReader 3.0.1_build3486\n')
            self.assertFalse(allowed())
            record.write_bytes(firmware.read_bytes())
            self.assertTrue(allowed())
            record.unlink()
            record.symlink_to(firmware)
            self.assertFalse(allowed())


if __name__ == '__main__':
    unittest.main()
