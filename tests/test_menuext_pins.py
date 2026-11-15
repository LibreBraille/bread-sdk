"""Boot-patched executables must remain eligible for menu registration."""
from pathlib import Path
import re
import unittest

ROOT = Path(__file__).resolve().parents[1]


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


if __name__ == '__main__':
    unittest.main()
