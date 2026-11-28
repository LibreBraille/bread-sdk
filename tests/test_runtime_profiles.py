"""Check native_profiles.h primary-vtable numbers against real firmware libraries.

Firmware is never part of the repository. Set BREAD_FIRMWARE_LIBS (or
CELLSHOCK_FIRMWARE_LIBS) to a directory with nls301/, br26/ and nls31/
subdirectories, each holding that build's libBreadCommon.so (and, for the
widget vtable checks, its stock libBaseApp.so); otherwise these tests skip.
"""
import hashlib
import os
from pathlib import Path
import re
import struct
import unittest

ROOT = Path(__file__).resolve().parents[1]
PROFILES = ROOT / 'runtime/source/native_profiles.h'
FIRMWARE = os.environ.get('BREAD_FIRMWARE_LIBS') or os.environ.get('CELLSHOCK_FIRMWARE_LIBS')
BUILDS = ('nls301', 'br26', 'nls31')
R_ARM_ABS32, R_ARM_RELATIVE = 2, 23
FIRST_SECONDARY = -112  # offset-to-top of the first secondary vtable (observer at +112)
FIELDS = ('ui baker hwlabel container_bytes prompt_bytes action_words activate_slot '
          'toggle_bytes toggle_value toggle_words edit_bytes edit_mode choice_bytes '
          'question_bytes question_confirm edit_words choice_words status_bytes status_words '
          'diff_bytes diff_words document_bytes document_words wait_bytes wait_progress wait_words '
          'value_bytes value_confirm value_cancel form_bytes form_confirm multiline_bytes '
          'loading_bytes dial_bytes dismiss_bytes primary_slots focus_get_slot focus_args_slot '
          'doc_bytes doc_prompt doc_exit doc_read_mode doc_unsaved doc_words '
          'edit_readonly edit_braille_table multiline_confirm content_unsaved multiline_words').split()
PRIMARY = FIELDS.index('primary_slots')
DOCUMENT = FIELDS[FIELDS.index('doc_bytes'):]
# Profile vtable-word fields, each mapped to the class whose _ZTV symbol size it records (zero
# means the class is absent).
VTABLES = {'action_words': '_ZTV11BasicAction', 'toggle_words': '_ZTV17ToggleValuePrompt',
           'edit_words': '_ZTV10EditPrompt', 'choice_words': '_ZTV19MultipleValuePrompt',
           'status_words': '_ZTV6Prompt', 'diff_words': '_ZTV10DiffPrompt',
           'document_words': '_ZTV23DocumentReaderContainer', 'wait_words': '_ZTV19PleaseWaitContainer',
           'doc_words': '_ZTV17SpeakableDocument', 'multiline_words': '_ZTV19MultilineEditPrompt'}
# Fields whose 0 means the class is not characterized on that firmware, though it exists there.
OPTIONAL = {'doc_words'}
SET_VALUE = '19EnterValueContainer8setValueERKNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEEb'


def profiles():
    """name -> (libBreadCommon sha256, primary_slots, focus_get_slot, focus_args_slot)."""
    text = PROFILES.read_text()
    entry = re.compile(r'\{"([\w.-]+)",\s*0x[0-9a-f]+,\s*\{\s*"(\w+)",\s*"(\w+)",\s*"(\w+)",\s*"(\w+)"\s*\},'
                       r'\s*"\w+",([^}]*)\}')
    result = {}
    for match in entry.finditer(text):
        # The primary-vtable fields, found by position since later fields follow them.
        values = match.group(6).split(',')[-len(FIELDS):]
        numbers = [int(value.strip(), 0) for value in values[PRIMARY:PRIMARY + 3]]
        result[match.group(1)] = (match.group(3), *numbers)
    return result


def widget_fields():
    """name -> (libBaseApp sha256, {field: value}) for every profile."""
    text = PROFILES.read_text()
    entry = re.compile(r'\{"([\w.-]+)",\s*0x[0-9a-f]+,\s*\{\s*"(\w+)",\s*"\w+",\s*"\w+",\s*"\w+"\s*\},'
                       r'\s*"\w+",([^}]*)\}')
    result = {}
    for match in entry.finditer(text):
        words = [value.strip() for value in match.group(3).split(',')]
        values = [('false', 'true').index(word) if word in ('false', 'true') else int(word, 0) for word in words]
        assert len(values) == len(FIELDS), (match.group(1), len(values))
        result[match.group(1)] = (match.group(2), dict(zip(FIELDS, values)))
    return result


class ProfileTable(unittest.TestCase):
    def test_menuext_entries_share_their_stock_entry_abi(self):
        table = widget_fields()
        # The libBaseApp copies older bread-menuext versions patched; nothing else differs.
        names = [name for name in table if '-menuext' in name]
        self.assertEqual(len(names), 4)
        for name in names:
            with self.subTest(name=name):
                self.assertEqual(table[name][1], table[name.split('-menuext')[0]][1])

    def test_nls_301_widgets_are_characterized(self):
        fields = widget_fields()['nls'][1]
        two_six = widget_fields()['braille-reader-2.6'][1]
        for field in FIELDS[7:PRIMARY]:
            with self.subTest(field=field):
                if field == 'choice_bytes':
                    self.assertEqual(fields[field], 192)
                else:
                    self.assertEqual(fields[field], two_six[field])

    def test_document_fields(self):
        # SpeakableDocument and its MultilineEditPrompt: 2.6's Document fields are 3.1's minus 8.
        expected = {'nls-3.1': (384, 0xf4, 0xfc, 0x10c, 0x15c, 48, 0xa4, 0xa6, 0x161, 0xc0, 110),
                    'braille-reader-2.6': (376, 0xec, 0xf4, 0x104, 0x154, 48, 0x9c, 0x9e, 0x159, 0xa8, 107)}
        table = widget_fields()
        for name, values in expected.items():
            with self.subTest(name=name):
                self.assertEqual(tuple(table[name][1][field] for field in DOCUMENT), values)
        three = table['nls-3.1'][1]
        two_six = table['braille-reader-2.6'][1]
        for field in ('doc_prompt', 'doc_exit', 'doc_read_mode', 'doc_unsaved'):
            self.assertEqual(three[field] - 8, two_six[field], field)
        # NLS 3.0.1's document is not characterized, so the runtime refuses documents there.
        nls = table['nls'][1]
        self.assertEqual([nls[field] for field in DOCUMENT if field != 'multiline_words'], [0] * (len(DOCUMENT) - 1))
        self.assertTrue(nls['multiline_words'])


class Elf32:
    """Just enough little-endian ELF32 to read a vtable and its dynamic relocations."""
    def __init__(self, data):
        if data[:4] != b'\x7fELF' or data[4] != 1 or data[5] != 1:
            raise ValueError('expected little-endian ELF32')
        self.data = data
        shoff, = struct.unpack_from('<I', data, 32)
        shentsize, shnum = struct.unpack_from('<HH', data, 46)
        self.sections = [struct.unpack_from('<10I', data, shoff + i * shentsize) for i in range(shnum)]
        dynsym = next(s for s in self.sections if s[1] == 11)  # SHT_DYNSYM
        strings = self.sections[dynsym[6]]
        self.symbols = []
        for offset in range(dynsym[4], dynsym[4] + dynsym[5], 16):
            name, value, size, info, other, index = struct.unpack_from('<IIIBBH', data, offset)
            end = data.index(b'\0', strings[4] + name)
            self.symbols.append((data[strings[4] + name:end].decode(), value, size))
        self.relocations = {}
        for section in self.sections:
            if section[1] == 9:  # SHT_REL
                for offset in range(section[4], section[4] + section[5], 8):
                    address, info = struct.unpack_from('<II', data, offset)
                    self.relocations[address] = (info & 0xff, info >> 8)

    def symbol(self, name):
        return next((value, size) for symbol, value, size in self.symbols if symbol == name)

    def word(self, address):
        for section in self.sections:
            if section[1] != 8 and section[3] <= address < section[3] + section[5]:  # not NOBITS
                return struct.unpack_from('<i', self.data, section[4] + address - section[3])[0]
        raise ValueError(f'address {address:#x} is not in the file')

    def target(self, address):
        """Name a vtable word's relocated target: symbol name, or None."""
        kind, index = self.relocations.get(address, (None, 0))
        if kind == R_ARM_ABS32:
            return self.symbols[index][0]
        if kind == R_ARM_RELATIVE:
            value = self.word(address) & ~1
            return next((name for name, start, _ in self.symbols if start & ~1 == value and name), None)
        return None


@unittest.skipUnless(FIRMWARE, 'set BREAD_FIRMWARE_LIBS to check against firmware libraries')
class PrimaryVtableProfiles(unittest.TestCase):
    def test_primary_slot_counts_and_focus_slots_match_firmware(self):
        table = profiles()
        self.assertEqual(len(table), 7)
        checked = set()
        for build in BUILDS:
            path = Path(FIRMWARE) / build / 'libBreadCommon.so'
            with self.subTest(build=build):
                self.assertTrue(path.is_file(), f'missing {path}')
                data = path.read_bytes()
                digest = hashlib.sha256(data).hexdigest()
                names = [name for name, value in table.items() if value[0] == digest]
                self.assertTrue(names, f'{build} libBreadCommon matches no profile')
                elf = Elf32(data)
                start, size = elf.symbol('_ZTV15PlatformBaseApp')
                words = [elf.word(start + 4 * i) for i in range(size // 4)]
                self.assertEqual(words[0], 0)
                self.assertEqual(elf.target(start + 4), '_ZTI15PlatformBaseApp')
                primary = words.index(FIRST_SECONDARY) - 2
                for name in names:
                    _, slots, get_slot, args_slot = table[name]
                    self.assertEqual(primary, slots, name)
                    self.assertEqual(elf.target(start + 8 + 4 * get_slot), '_ZN7BaseApp10onFocusGetEv', name)
                    self.assertEqual(elf.target(start + 8 + 4 * args_slot),
                                     '_ZN7BaseApp22onFocusGetWithArgumentER4Args', name)
                    checked.add(name)
        self.assertEqual(checked, set(table))

    def test_widget_vtable_words_match_firmware(self):
        table = widget_fields()
        checked = set()
        for build in BUILDS:
            path = Path(FIRMWARE) / build / 'libBaseApp.so'
            with self.subTest(build=build):
                self.assertTrue(path.is_file(), f'missing {path}')
                data = path.read_bytes()
                digest = hashlib.sha256(data).hexdigest()
                names = [name for name, value in table.items() if value[0] == digest]
                self.assertTrue(names, f'{build} libBaseApp matches no profile')
                elf = Elf32(data)
                sizes = {name: size for name, _, size in elf.symbols}
                for name in names:
                    fields = table[name][1]
                    for field, vtable in VTABLES.items():
                        if field in OPTIONAL and not fields[field]:
                            continue
                        self.assertEqual(fields[field], sizes.get(vtable, 0) // 4, f'{name} {field}')
                    if fields['doc_words']:
                        # The words the runtime's copy overrides: onFocus (30) and onKey (33).
                        start, _ = elf.symbol('_ZTV17SpeakableDocument')
                        self.assertEqual(elf.target(start + 4 * 30), '_ZN9Container7onFocusEv', name)
                        self.assertTrue((elf.target(start + 4 * 33) or '').startswith('_ZN17SpeakableDocument5onKey'), name)
                    self.assertTrue('_ZNK' + SET_VALUE in sizes or '_ZN' + SET_VALUE in sizes, name)
                    checked.add(name)
        self.assertEqual(checked, {'nls', 'braille-reader-2.6', 'nls-3.1'})


if __name__ == '__main__':
    unittest.main()
