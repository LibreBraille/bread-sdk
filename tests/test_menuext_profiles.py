"""bread-menuext patches libBaseApp, and the runtime recognises the reader by libBaseApp's hash.

Each patched libBaseApp needs a matching *-menuext profile in native_profiles.h, or apps fail
to open on readers with the menu extension installed.
"""
from pathlib import Path
import re
import unittest

ROOT = Path(__file__).resolve().parents[1]
PROFILES = ROOT / 'runtime/source/native_profiles.h'
PATCHES = ROOT / 'menuext/package/patches'


def profiles():
    """name -> (libBaseApp sha256, other fingerprints, remaining fields) for every profile."""
    entry = re.compile(r'\{"([\w.-]+)",\s*(0x[0-9a-f]+),\s*\{\s*"(\w+)",\s*"(\w+)",\s*"(\w+)",\s*"(\w+)"\s*\},'
                       r'\s*"(\w+)",([^}]*)\}')
    result = {}
    for match in entry.finditer(PROFILES.read_text()):
        fields = (match.group(2), match.group(7), *(value.strip() for value in match.group(8).split(',')))
        result[match.group(1)] = (match.group(3), match.group(4, 5, 6), fields)
    return result


def lib_base_app_patches():
    """firmware directory -> (stock libBaseApp sha256, patched libBaseApp sha256)."""
    result = {}
    for manifest in sorted(PATCHES.glob('*/manifest')):
        lines = [line.split() for line in manifest.read_text().splitlines()
                 if line.strip() and not line.startswith('#')]
        found = [line for line in lines if line[0] == 'libBaseApp']
        assert len(found) == 1, manifest
        result[manifest.parent.name] = (found[0][3], found[0][4])
    return result


class MenuextProfiles(unittest.TestCase):
    def test_every_patched_lib_base_app_has_a_menuext_profile(self):
        table = profiles()
        by_hash = {value[0]: name for name, value in table.items()}
        patches = lib_base_app_patches()
        self.assertTrue(patches)
        for firmware, (stock, patched) in patches.items():
            with self.subTest(firmware=firmware):
                self.assertIn(stock, by_hash, 'stock libBaseApp has no runtime profile')
                self.assertIn(patched, by_hash, 'patched libBaseApp has no runtime profile')
                stock_name, patched_name = by_hash[stock], by_hash[patched]
                self.assertFalse(stock_name.endswith('-menuext'), stock_name)
                self.assertEqual(patched_name, stock_name + '-menuext')
                # The patch changes only libBaseApp, so everything else matches the stock profile.
                self.assertEqual(table[patched_name][1:], table[stock_name][1:])

    def test_patched_firmware_and_profiled_firmware_are_the_same_set(self):
        table = profiles()
        patches = lib_base_app_patches()
        stock = {value[0] for name, value in table.items() if not name.endswith('-menuext')}
        menuext = {value[0] for name, value in table.items() if name.endswith('-menuext')}
        self.assertEqual({hashes[0] for hashes in patches.values()}, stock)
        self.assertEqual({hashes[1] for hashes in patches.values()}, menuext)
        self.assertEqual(len(table), 2 * len(patches))


if __name__ == '__main__':
    unittest.main()
