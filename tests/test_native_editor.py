"""The editor's vtable copy (create_editor_now) without loading firmware libraries.

The runtime copies MultilineEditPrompt's vtable to hook its key handler. It must copy the whole
_ZTV symbol, as the profile records its size (multiline_words), and no word past it. Fake
firmware symbols, exported with -rdynamic, stand in for the constructors: the vtable is followed
by marker words that a copy past its end would pick up."""
from pathlib import Path
import os
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]

PROGRAM = r'''
#include "native_runtime.cpp"
#include <cassert>
#include <cstring>
#include <new>
static void delete_object(void *p) { ::operator delete(p); }
static int key_calls;
static bool fake_editor_key(void *, const void *) { ++key_calls; return true; }
/* The vtable: 107 words (2.6) as the profile says, then markers that are not part of it. */
struct FakeVtable { void *words[107]; void *after[8]; };
extern "C" FakeVtable fake_multiline __asm__("_ZTV19MultilineEditPrompt");
FakeVtable fake_multiline;
static void *label_vtable[2] = {nullptr, reinterpret_cast<void*>(delete_object)};
extern "C" void fake_label(void *p, const std::string &) __asm__("_ZN5LabelC1ERKNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEE");
extern "C" void fake_label(void *p, const std::string &) { *static_cast<void***>(p) = label_vtable; }
extern "C" void fake_container(void *, const std::string &, void *, void *, Shared)
    __asm__("_ZN9ContainerC1ERKNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEEP7BaseAppPS_St10shared_ptrI5LabelE");
extern "C" void fake_container(void *, const std::string &, void *, void *, Shared) {}
extern "C" void fake_container_d0(void *p) __asm__("_ZN9ContainerD0Ev");
extern "C" void fake_container_d0(void *p) { ::operator delete(p); }
extern "C" void fake_editor(void *, const Shared &, const std::string &, void *)
    __asm__("_ZN19MultilineEditPromptC1ERKSt10shared_ptrI5LabelERKNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEEP9Container");
extern "C" void fake_editor(void *, const Shared &, const std::string &, void *) {}
extern "C" Shared fake_add_prompt(void *, Shared) __asm__("_ZN9Container9addPromptESt10shared_ptrI6PromptE");
extern "C" Shared fake_add_prompt(void *, Shared prompt) { return prompt; }
int main() {
    const bread_native::Profile *classic = nullptr;
    for (const auto &candidate : bread_native::profiles) if (!std::strcmp(candidate.name, "braille-reader-2.6")) classic = &candidate;
    assert(classic && classic->multiline_words == 107);
    for (int i = 0; i < 107; ++i) fake_multiline.words[i] = reinterpret_cast<void*>(uintptr_t(0x1000 + i));
    fake_multiline.words[4] = reinterpret_cast<void*>(delete_object);           // deleting destructor (dispose 2)
    fake_multiline.words[17] = reinterpret_cast<void*>(fake_editor_key);        // handleKeyCombination
    for (auto &word : fake_multiline.after) word = reinterpret_cast<void*>(uintptr_t(0xdead0000));
    {
        BrtRuntime rt;
        rt.profile = classic;
        BrtRuntime::instance = &rt;
        rt.create_editor_now(2, 65, BRT_NO_PARENT, "Notes", "hi");
        assert(rt.nodes.size() == 2 && rt.nodes[1]->editor);
        for (int i = 0; i < 107; ++i)
            if (i != 17) assert(rt.editor_table[i] == fake_multiline.words[i]);
        assert(rt.editor_table[17] == reinterpret_cast<void*>(BrtRuntime::editor_key));
        assert(reinterpret_cast<void*>(rt.original_editor_key) == reinterpret_cast<void*>(fake_editor_key));
        for (size_t i = 107; i < rt.editor_table.size(); ++i) assert(!rt.editor_table[i]);   // nothing past it
        /* A profile whose vtable would not fit the copy is refused, not overrun. */
        static bread_native::Profile wide = *classic;
        wide.multiline_words = static_cast<int>(rt.editor_table.size()) + 1;
        auto saved = rt.editor_table;   // the first editor still uses it
        rt.editor_table.fill(nullptr);
        rt.profile = &wide;
        bool refused = false;
        try { rt.create_editor_now(3, 66, BRT_NO_PARENT, "Notes", ""); }
        catch (const std::exception &e) { refused = std::string(e.what()) == "editor unavailable for this firmware profile"; }
        assert(refused && rt.nodes.size() == 2);
        rt.editor_table = saved;
        rt.profile = classic;
        BrtRuntime::instance = nullptr;
    }
    puts("native editor tests passed");
}
'''


@unittest.skipUnless(os.name == 'posix' and shutil.which('g++'), 'requires Linux C++ toolchain')
class NativeEditor(unittest.TestCase):
    def test_editor_vtable_copy_is_the_profile_size(self):
        sdk = ROOT / 'runtime/source'
        with tempfile.TemporaryDirectory() as temporary:
            source = Path(temporary) / 'editor.cpp'
            binary = Path(temporary) / 'editor'
            source.write_text(PROGRAM)
            subprocess.run(['g++', '-std=c++17', '-O1', '-Wno-subobject-linkage', '-I' + str(sdk), str(source),
                            str(sdk / 'native_keys.cpp'), '-rdynamic', '-ldl', '-pthread', '-o', str(binary)], check=True)
            result = subprocess.run([str(binary)], capture_output=True, text=True, timeout=30)
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertIn('native editor tests passed', result.stdout)


if __name__ == '__main__':
    unittest.main()
