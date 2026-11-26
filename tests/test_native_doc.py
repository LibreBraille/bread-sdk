"""The runtime's document (brt_create_doc and the brt_doc_* calls) over a fake SpeakableDocument.

Showing the firmware's document, its drawing and its own editing keys need the firmware and are
covered by the emulator acceptance runs. This checks the host-testable half: the profile fields,
the projection rules, construction (the vtable copy and its hooks, the exit function), Exit and the
context-menu key in the key hook, and focus.

The fakes are the firmware's exported symbols, defined here under their mangled names and exported
with -rdynamic, which the runtime resolves with dlsym as it does on the reader. A 64-bit host
cannot hold the 32-bit object layout (its pointers and std::function are larger), so the fake
document is laid out by a test profile with the same fields at aligned host offsets."""
from pathlib import Path
import os
import shutil
import subprocess
import tempfile
import unittest

import sanitizers

ROOT = Path(__file__).resolve().parents[1]

PROGRAM = r'''
#include "native_runtime.cpp"
#include <cassert>
#include <cstring>
#include <new>
using C = BrtRuntime::Container;
using K = BrtRuntime::ContainerKind;
static const bread_native::Profile *find(const char *name) {
    for (const auto &candidate : bread_native::profiles) if (!std::strcmp(candidate.name, name)) return &candidate;
    return nullptr;
}
/* The test profile: 3.1's, with the Document fields at host-aligned offsets. */
static bread_native::Profile host;
static size_t prompt_edit() { return host.edit_mode; }

/* ---- the fake firmware ---- */
static unsigned char prompt[512];             // the document's MultilineEditPrompt
static void *ctor_parent; static std::string ctor_label("unset");
static int d0_calls, focus_calls, key_calls, enable_calls;
static bool firmware_handles = true, firmware_exits, firmware_closes;
static void *fake_current;
static void *parent_of_doc;
static int cursor = 42;
static std::function<void()> &exit_function(void *doc) {
    return *reinterpret_cast<std::function<void()>*>(static_cast<char*>(doc) + host.doc_exit);
}
static void fake_d0(void *doc) {
    ++d0_calls;
    exit_function(doc).~function();
    ::operator delete(doc);
}
static void fake_focus(void *) { ++focus_calls; }
static bool fake_key(void *doc, const void *) {
    ++key_calls;
    if (firmware_exits) exit_function(doc)();
    if (firmware_closes) fake_current = parent_of_doc;
    return firmware_handles;
}
extern "C" void *fake_doc_vtable[48] __asm__("_ZTV17SpeakableDocument");
void *fake_doc_vtable[48];
extern "C" void fake_doc_ctor(void *, const std::string &, void *)
    __asm__("_ZN17SpeakableDocumentC1ERKNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEEP9Container");
extern "C" void fake_doc_ctor(void *doc, const std::string &label, void *parent) {
    std::memset(doc, 0, host.doc_bytes);
    *static_cast<void***>(doc) = fake_doc_vtable + 2;
    new (static_cast<char*>(doc) + host.doc_exit) std::function<void()>();
    *reinterpret_cast<void**>(static_cast<char*>(doc) + host.doc_prompt) = prompt;
    prompt[prompt_edit()] = 1;                // born in edit mode
    ctor_parent = parent; ctor_label = label;
}
extern "C" int fake_cursor(void *) __asm__("_ZN8Document12getCursorPosEv");
extern "C" int fake_cursor(void *) { return cursor; }
extern "C" void fake_enable(void *) __asm__("_ZN10EditPrompt14enableEditModeEv");
extern "C" void fake_enable(void *p) { ++enable_calls; static_cast<unsigned char*>(p)[prompt_edit()] = 1; }
extern "C" void fake_set_current(void *, void *, bool, bool) __asm__("_ZN7BaseApp19setCurrentContainerEP9Containerbb");
extern "C" void fake_set_current(void *, void *container, bool, bool) { fake_current = container; }
static void *current_of(void *) { return fake_current; }
/* Keys: the fake combination keeps the event's words, and the keymap is this table. */
static bool edit_exit_bound;
static void copy_combo(void *combo, const void *event) { std::memcpy(combo, event, 20); }
static void no_destroy(void *) {}
static int keymap(void *, const void *combo, const char *context, char *out, size_t size) {
    uint32_t code = static_cast<const uint32_t*>(combo)[3];
    const char *name = "";
    bool edit = !std::strcmp(context, "EditPrompt"), multi = !std::strcmp(context, "MultilineEditPrompt");
    if (code == 0xF811) name = !std::strcmp(context, "Container") ? "Exit" : edit && edit_exit_bound ? "Exit" : "";
    else if (code == 0xF840) name = !std::strcmp(context, "Container") ? "Exit" : edit ? "BackSpace" : "";
    else if (code == 0xF813) name = !std::strcmp(context, "BaseBookshelf") ? "ContextualMenu" : "";
    (void)multi;
    std::snprintf(out, size, "%s", name);
    return *name ? 1 : 0;
}
static uint32_t (&press(uint32_t code))[5] {
    static uint32_t event[5];
    uint32_t value[5] = {2, 255, 0, code, 1};
    std::memcpy(event, value, sizeof event);
    return event;
}
static size_t events_of(BrtRuntime &rt, BrtEventKind kind) {
    size_t n = 0;
    for (const auto &e : rt.events) n += e.kind == kind;
    return n;
}

int main() {
    // 1. Profiles: the document fields per firmware; 3.0.1 refuses documents.
    auto nls31 = find("nls-3.1"), classic = find("braille-reader-2.6"), nls301 = find("nls");
    assert(nls31 && nls31->doc_bytes == 384 && nls31->doc_prompt == 0xf4 && nls31->doc_exit == 0xfc &&
           nls31->doc_read_mode == 0x10c && nls31->doc_unsaved == 0x15c && nls31->doc_words == 48 &&
           nls31->edit_readonly == 0xa4 && nls31->edit_braille_table == 0xa6 && nls31->multiline_confirm == 0x161 &&
           nls31->content_unsaved == 0xc0 && nls31->multiline_words == 110);
    assert(classic && classic->doc_bytes == 376 && classic->doc_prompt == 0xec && classic->doc_exit == 0xf4 &&
           classic->doc_read_mode == 0x104 && classic->doc_unsaved == 0x154 && classic->doc_words == 48 &&
           classic->edit_readonly == 0x9c && classic->edit_braille_table == 0x9e && classic->multiline_confirm == 0x159 &&
           classic->content_unsaved == 0xa8 && classic->multiline_words == 107);
    assert(nls301 && !nls301->doc_bytes && !nls301->doc_words && !nls301->edit_readonly);
    for (const auto &candidate : bread_native::profiles)
        assert(static_cast<size_t>(candidate.doc_words) <= BrtRuntime().doc_table.size());
    host = *nls31;
    host.doc_bytes = 0x200; host.doc_prompt = 0xf8; host.doc_exit = 0x100; host.doc_read_mode = 0x130; host.doc_unsaved = 0x160;
    fake_doc_vtable[6] = reinterpret_cast<void*>(fake_d0);
    fake_doc_vtable[30] = reinterpret_cast<void*>(fake_focus);
    fake_doc_vtable[33] = reinterpret_cast<void*>(fake_key);

    BrtRuntime rt;
    BrtRuntime::instance = &rt;
    rt.profile = nls301;
    assert(brt_create_doc(&rt, 70, 0, 0) == -1 && std::string(brt_error()) == "document unavailable for this firmware profile");
    rt.profile = &host;

    // 2. The projection: a document needs a parent, ids are unique, it holds no rows or widgets.
    rt.native_depth = 1;
    assert(brt_create_doc(&rt, 70, BRT_NO_PARENT, 0) == -1 && std::string(brt_error()) == "a dialog needs a parent to return to");
    assert(brt_create_doc(&rt, 70, 42, 0) == -1 && std::string(brt_error()) == "unknown parent container");
    assert(brt_create_doc(&rt, 70, 0, 0x80000000u) == -1 && std::string(brt_error()) == "invalid document flags");
    assert(brt_create_doc(&rt, 70, 0, 0) == 1);
    assert(brt_create_doc(&rt, 70, 0, 0) == -1 && std::string(brt_error()) == "duplicate container id");
    BrtRow rows[] = {{1, "x"}};
    assert(brt_set_rows(&rt, 70, rows, 1) == -1 && std::string(brt_error()) == "only list containers and forms hold rows and widgets");
    assert(brt_add_status(&rt, 70, 2, "x", 0) == -1);
    const uint32_t keys[] = {0xF811};
    assert(brt_set_keys(&rt, 70, keys, 1, 0) == 1);
    assert(brt_create_message(&rt, 71, 70, "over it", 0, 0) == 1);       // dialogs go over a document
    assert(brt_destroy_container(&rt, 70) == -1 && std::string(brt_error()) == "container has children; destroy them first");
    assert(brt_destroy_container(&rt, 71) == 1 && brt_destroy_container(&rt, 70) == 1);
    rt.pending.clear(); rt.native_depth = 0; rt.projected_containers.resize(1);

    // 3. Construction: the firmware's constructor with an empty label and the parent's Container,
    // the vtable copy with focus and key hooked, the prompt, an exit function.
    int root_native = 0;
    rt.nodes.front()->native = Shared(&root_native, [](void *) {});
    rt.current_container = current_of; fake_current = &root_native;
    rt.combination_ctor = copy_combo; rt.combination_destroy = no_destroy; rt.command = keymap;
    rt.create_doc_now(5, 70, 0, 0);
    assert(rt.nodes.size() == 2);
    auto doc = rt.nodes.back();
    void *native = doc->native.get();
    parent_of_doc = &root_native; fake_current = native;   // showing
    assert(doc->kind == K::Doc && doc->id == 70 && doc->parent == rt.nodes.front());
    assert(ctor_label.empty() && ctor_parent == &root_native);
    assert(*static_cast<void***>(native) == rt.doc_table.data() + 2);
    assert(rt.doc_table[33] == reinterpret_cast<void*>(BrtRuntime::doc_key) &&
           rt.doc_table[30] == reinterpret_cast<void*>(BrtRuntime::doc_focus) && rt.doc_table[6] == fake_doc_vtable[6]);
    assert(doc->doc_prompt == prompt && exit_function(native));
    for (size_t i = host.doc_words; i < rt.doc_table.size(); ++i) assert(!rt.doc_table[i]);

    // 4. Exit is EXIT (BREAD_EVENT_BACK), once per key, and never closes the document.
    ++rt.key_serial;
    exit_function(native)();                   // the firmware's exit function (Document::onDiscard)
    exit_function(native)();
    assert(rt.events.size() == 1 && rt.events[0].kind == BRT_EVENT_EXIT && rt.events[0].container == 70);
    rt.events.clear();
    // Exit while editing, not bound by the editing keymap: taken before the firmware.
    edit_exit_bound = false; key_calls = 0;
    assert(BrtRuntime::doc_key(native, press(0xF811)) && key_calls == 0);
    assert(rt.events.size() == 1 && rt.events[0].kind == BRT_EVENT_EXIT);
    rt.events.clear();
    // Bound by the editing keymap: the editor's, whose exit function reports it, once.
    edit_exit_bound = true; firmware_exits = true;
    assert(BrtRuntime::doc_key(native, press(0xF811)) && key_calls == 1);
    assert(rt.events.size() == 1 && rt.events[0].kind == BRT_EVENT_EXIT);
    rt.events.clear();
    // Dot 7 is BackSpace while editing, though Container binds it to Exit: the editor's.
    firmware_exits = false;
    assert(BrtRuntime::doc_key(native, press(0xF840)) && key_calls == 2 && rt.events.empty());
    // Out of edit mode it is Exit.
    prompt[prompt_edit()] = 0;
    assert(BrtRuntime::doc_key(native, press(0xF840)) && key_calls == 2 && events_of(rt, BRT_EVENT_EXIT) == 1);
    prompt[prompt_edit()] = 1;
    rt.events.clear();
    // Should the firmware close it to its parent, it is shown again and that is an Exit.
    rt.running = true; rt.focused = true; firmware_closes = true;
    assert(BrtRuntime::doc_key(native, press(0x2801)));
    assert(fake_current == native && rt.events.size() == 1 && rt.events[0].kind == BRT_EVENT_EXIT);
    firmware_closes = false; rt.events.clear();
    assert(std::find(rt.nodes.begin(), rt.nodes.end(), doc) != rt.nodes.end() && !events_of(rt, BRT_EVENT_CLOSED));

    // 5. The context-menu key is MENU with the cursor; a key the app takes goes to it first.
    assert(BrtRuntime::doc_key(native, press(0xF813)) && key_calls == 3);
    assert(rt.events.size() == 1 && rt.events[0].kind == BRT_EVENT_MENU && rt.events[0].row == 0 && rt.events[0].value == 42);
    rt.events.clear();
    doc->keys = {0xF811};
    assert(BrtRuntime::doc_key(native, press(0xF811)) && key_calls == 3);
    assert(rt.events.size() == 1 && rt.events[0].kind == BRT_EVENT_KEY && rt.events[0].value == 0xF811);
    doc->keys.clear(); rt.events.clear();
    // Other keys are the firmware's; one it leaves goes to the app with BRT_KEYS_UNHANDLED.
    firmware_handles = false; doc->key_flags = BRT_KEYS_UNHANDLED;
    assert(BrtRuntime::doc_key(native, press(0x2803)) && key_calls == 4 && rt.events.size() == 1 &&
           rt.events[0].kind == BRT_EVENT_KEY && rt.events[0].value == 0x2803);
    firmware_handles = true; doc->key_flags = 0; rt.events.clear();

    // 6. Focus: the firmware's onFocus, then edit mode again if it was left.
    prompt[prompt_edit()] = 0;
    BrtRuntime::doc_focus(native);
    assert(focus_calls == 1 && enable_calls == 1 && prompt[prompt_edit()] == 1);
    BrtRuntime::doc_focus(native);
    assert(focus_calls == 2 && enable_calls == 1);      // already editing
    assert(!rt.native_depth);

    // 7. Destroying keeps it for the grace period; its deleting destructor frees it once.
    fake_current = &root_native; rt.current = &root_native;
    rt.destroy_node(doc);
    assert(rt.nodes.size() == 1 && d0_calls == 0);
    doc.reset();
    rt.retired.clear();
    assert(d0_calls == 1);

    rt.running = false;
    BrtRuntime::instance = nullptr;
    puts("native document tests passed");
}
'''


@unittest.skipUnless(os.name == 'posix' and shutil.which('g++'), 'requires Linux C++ toolchain')
class NativeDoc(unittest.TestCase):
    def build(self, temporary, flags):
        sdk = ROOT / 'runtime/source'
        source = Path(temporary) / 'doc.cpp'
        binary = Path(temporary) / 'doc'
        source.write_text(PROGRAM)
        subprocess.run(['g++', '-std=c++17', '-O1', '-Wall', '-Wno-subobject-linkage', *flags, '-I' + str(sdk),
                        str(source), str(sdk / 'native_keys.cpp'), '-rdynamic', '-ldl', '-pthread', '-o', str(binary)],
                       check=True)
        return binary

    def test_document(self):
        with tempfile.TemporaryDirectory() as temporary:
            binary = self.build(temporary, sanitizers.flags())
            result = subprocess.run([str(binary)], capture_output=True, text=True, timeout=60, env=sanitizers.ENVIRONMENT)
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertIn('native document tests passed', result.stdout)


if __name__ == '__main__':
    unittest.main()
