"""Exercise the native text field (EditPrompt) and choice row (MultipleValuePrompt) logic without
loading firmware libraries.

Constructing the widgets and the firmware's editing, validation and selection-list behavior need
the firmware environment and are covered by the emulator UI tests. This checks the host-testable
half.

It covers the per-firmware ABI facts, request validation, the value getters, and queueing while a
native callback is in flight. A commit (the root Container's onValidate override) records the
value as UTF-8 and reports the row before running the stock body, typing is kept when a key moves
the cursor off the field being edited and put back when Exit cancels it, a choice's value-changed
callback records the index, and an uncharacterized firmware refuses both widgets.
"""
from pathlib import Path
import os
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


@unittest.skipUnless(os.name == 'posix' and shutil.which('g++'), 'requires Linux C++ toolchain')
class NativeWidgets(unittest.TestCase):
    def test_text_commit_choice_callback_and_validation(self):
        sdk = ROOT / 'runtime/source'
        with tempfile.TemporaryDirectory() as temporary:
            source = Path(temporary) / 'widgets.cpp'
            binary = Path(temporary) / 'widgets'
            source.write_text(r'''
#include "native_runtime.cpp"
#include <cassert>
#include <cstring>
#include <string>
/* 3.0.1's EnterValueContainer::setValue is non-const: only the _ZN name exists here. */
extern "C" void fake_set_value(const void *, const std::string &, bool)
    __asm__("_ZN19EnterValueContainer8setValueERKNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEEb");
static bool set_value_throws;
extern "C" void fake_set_value(const void *, const std::string &, bool) { if (set_value_throws) throw std::bad_alloc(); }
static int validated, discarded;
static void *seen_container, *seen_prompt;
static const std::wstring *seen_value;
static void fake_validate(void *container, void *prompt, const std::wstring *value) {
    ++validated; seen_container = container; seen_prompt = prompt; seen_value = value;
}
static void fake_discard(void *, void *) { ++discarded; }
/* One fake EditPrompt's shown text and the fake Container's cursor, for the key tests. */
static std::string shown;
static int cursor;
std::string fake_get_value(void *) __asm__("_ZN10EditPrompt8getValueB5cxx11Ev");
std::string fake_get_value(void *) { return shown; }
void fake_put_value(void *, const std::string &, bool) __asm__("_ZN10EditPrompt8setValueERKNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEEb");
void fake_put_value(void *, const std::string &value, bool) { shown = value; }
void fake_refresh(void *) __asm__("_ZN6Prompt14refreshDisplayEv");
void fake_refresh(void *) {}
int fake_current_index(const void *) __asm__("_ZNK9Container15getCurrentIndexEv");
int fake_current_index(const void *) { return cursor; }
/* The firmware's key handling, for a field being edited: KEY_MOVE leaves edit mode through the
 * validator's onDiscard and moves the cursor to the next row, KEY_EXIT cancels through onDiscard
 * and stays, KEY_LEAVE leaves edit mode without onDiscard and moves. */
enum { KEY_MOVE, KEY_EXIT, KEY_LEAVE };
static int firmware_key;
static unsigned char *editing_field;
static bool fake_root_key(void *container, const void *) {
    editing_field[0xa5] = 0;
    if (firmware_key != KEY_LEAVE) BrtRuntime::root_discard(container, editing_field);
    if (firmware_key != KEY_EXIT) cursor = 1;
    return true;
}
static const bread_native::Profile *find(const char *name) {
    for (const auto &candidate : bread_native::profiles) if (!std::strcmp(candidate.name, name)) return &candidate;
    return nullptr;
}
int main() {
    auto nls31 = find("nls-3.1"), classic = find("braille-reader-2.6"), nls301 = find("nls");
    assert(nls31 && nls31->edit_bytes == 288 && nls31->edit_mode == 0xa5 && nls31->choice_bytes == 224);
    assert(classic && classic->edit_bytes == 280 && classic->edit_mode == 0x9d && classic->choice_bytes == 216);
    // 3.0.1 is 2.6's ABI except MultipleValuePrompt, which lacks 2.6's trailing std::string.
    assert(nls301 && nls301->edit_bytes == 280 && nls301->edit_mode == 0x9d && nls301->choice_bytes == 192);
    assert(nls301->diff_bytes == 0 && find("nls-menuext")->choice_bytes == 192);
    /* Every widget field zero, as in the profile of an uncharacterized firmware. */
    static bread_native::Profile blank = *nls301;
    blank.toggle_bytes = blank.toggle_value = 0; blank.toggle_words = 0;
    blank.edit_bytes = blank.edit_mode = blank.choice_bytes = blank.question_bytes = blank.question_confirm = 0;
    blank.edit_words = blank.choice_words = 0;
    blank.status_bytes = 0; blank.status_words = 0; blank.diff_bytes = 0; blank.diff_words = 0;
    blank.document_bytes = 0; blank.document_words = 0; blank.wait_bytes = blank.wait_progress = 0; blank.wait_words = 0;
    blank.value_bytes = blank.value_confirm = blank.value_cancel = blank.form_bytes = blank.form_confirm = 0;
    blank.multiline_bytes = blank.loading_bytes = blank.dial_bytes = blank.dismiss_bytes = 0;
    const bread_native::Profile *unknown = &blank;

    BrtRuntime runtime;
    runtime.profile = nls31;
    BrtRuntime::instance = &runtime;
    runtime.original_validate = fake_validate;
    runtime.original_discard = fake_discard;

    // Commit: value recorded as UTF-8, row reported, then the stock body runs with the same args.
    unsigned char field[288] = {0}, container = 0, stranger = 0;
    runtime.root_node().texts.push_back({field, 20, "Bob", {}});
    std::wstring typed = L"hé €\U0001F600";
    BrtRuntime::root_validate(&container, field, &typed);
    const std::string committed = "h\xc3\xa9 \xe2\x82\xac\xf0\x9f\x98\x80";
    assert(runtime.root_node().texts[0].value == committed);
    assert(runtime.events.size() == 1 && runtime.events[0].row == 20 && runtime.events[0].kind == BRT_EVENT_ACTIVATED);
    assert(validated == 1 && seen_container == &container && seen_prompt == field && seen_value == &typed);
    char buffer[64];
    assert(brt_text_value(&runtime, 0, 20, buffer, sizeof buffer) == 11 && committed == buffer);
    assert(brt_text_value(&runtime, 0, 20, buffer, 3) == 11 && !std::strcmp(buffer, "h\xc3"));  // truncated, terminated
    assert(brt_text_value(&runtime, 0, 20, nullptr, 0) == 11);                                // length query
    assert(brt_text_value(&runtime, 0, 21, buffer, sizeof buffer) == -1);                     // unknown id

    // A field we do not own (another Container's validator path): stock body only.
    std::wstring other = L"x";
    BrtRuntime::root_validate(&container, &stranger, &other);
    assert(validated == 2 && runtime.events.size() == 1 && runtime.root_node().texts[0].value == committed);
    // Closing: nothing recorded or reported.
    runtime.closing = true;
    BrtRuntime::root_validate(&container, field, &other);
    assert(runtime.events.size() == 1 && runtime.root_node().texts[0].value == committed);
    runtime.closing = false;
    // Cancel runs the stock body and is never reported (restoring the value needs the firmware).
    BrtRuntime::root_discard(&container, field);
    assert(discarded == 1 && runtime.events.size() == 1);

    // Choice: the std::any the firmware hands back is the option index given to addValue.
    unsigned char choice[224] = {0};
    runtime.root_node().choices.push_back({choice, 30, 1, {}});
    runtime.choice_changed(runtime.nodes[0], 30, std::any(2));
    assert(brt_choice_value(&runtime, 0, 30) == 2);
    assert(runtime.events.size() == 2 && runtime.events[1].row == 30 && runtime.events[1].kind == BRT_EVENT_ACTIVATED);
    runtime.choice_changed(runtime.nodes[0], 30, std::any(std::string("2")));       // not ours: ignored
    runtime.choice_changed(runtime.nodes[0], 30, std::any(-1));
    runtime.choice_changed(runtime.nodes[0], 31, std::any(0));                      // unknown row
    assert(brt_choice_value(&runtime, 0, 30) == 2 && runtime.events.size() == 2);
    assert(brt_choice_value(&runtime, 0, 31) == -1);

    // Requests are validated when made.
    const char *speeds[] = {"Slow", "Fast"};
    const char *holes[] = {"Slow", nullptr};
    assert(brt_add_choice(&runtime, 0, 31, "Speed", speeds, 2, 2) == -1);    // initial out of range
    assert(brt_add_choice(&runtime, 0, 31, "Speed", holes, 2, 0) == -1);     // null option
    assert(brt_add_choice(&runtime, 0, 31, "Speed", speeds, 0, 0) == -1);    // no options
    assert(brt_add_text(&runtime, 0, 22, "Name", "", 4) == -1);              // unknown flag
    assert(brt_add_text(&runtime, 0, 22, "Name", nullptr, 0) == -1);
    runtime.projected_containers[0].items = {{BrtRuntime::Kind::Text, 20, 0}, {BrtRuntime::Kind::Choice, 30, 2}};
    assert(brt_add_text(&runtime, 0, 30, "Dup", "", 0) == -1);               // ids are shared by all widgets
    assert(std::string(brt_error()) == "duplicate widget id");
    assert(brt_set_text(&runtime, 0, 30, "x") == -1);                        // a choice, not a text field
    assert(brt_set_choice(&runtime, 0, 30, 2) == -1);                        // index out of range
    assert(brt_set_choice(&runtime, 0, 20, 0) == -1);                        // a text field, not a choice
    assert(brt_set_cursor(&runtime, 0, 2) == -1);                            // only two rows will exist

    // While a native callback is in flight, valid updates queue (nothing touches the firmware).
    runtime.native_depth = 1;
    assert(brt_set_text(&runtime, 0, 20, "Carol") == 1);
    assert(brt_set_choice(&runtime, 0, 30, 0) == 1);
    assert(brt_set_cursor(&runtime, 0, 1) == 1);
    assert(brt_add_text(&runtime, 0, 22, "Name", "", BRT_TEXT_SILENT | BRT_TEXT_NUMERIC) == 1);
    assert(runtime.pending.size() == 4);
    assert(brt_text_value(&runtime, 0, 20, buffer, sizeof buffer) == 11);   // reflects applied state only
    assert(brt_choice_value(&runtime, 0, 30) == 2);
    runtime.pending.clear(); runtime.native_depth = 0;

    // A firmware whose widget ABI is not characterized refuses, never guesses.
    runtime.profile = unknown;
    assert(brt_add_text(&runtime, 0, 40, "Name", "", 0) == -1);
    assert(std::string(brt_error()) == "text field unavailable for this firmware profile");
    assert(brt_add_choice(&runtime, 0, 41, "Speed", speeds, 2, 0) == -1);
    assert(std::string(brt_error()) == "choice row unavailable for this firmware profile");

    runtime.root_node().texts.clear(); runtime.root_node().choices.clear();

    // A value dialog's confirm keeps the value and answers 1; its cancel answers 0 even when
    // putting the field back throws (it runs inside the firmware's close on the key thread).
    runtime.libraries[0] = dlopen(nullptr, RTLD_NOW);
    auto value = std::make_shared<BrtRuntime::Container>();
    value->kind = BrtRuntime::ContainerKind::Value; value->id = 33; value->serial = 77;
    value->parent = runtime.nodes.front();
    value->native = Shared(new int(0), [](void *p) { delete static_cast<int*>(p); });
    runtime.nodes.push_back(value);
    runtime.events.clear();
    runtime.value_confirmed(value, "kept");
    assert(value->answer == "kept" && runtime.events.size() == 1 &&
           runtime.events[0].kind == BRT_EVENT_ANSWERED && runtime.events[0].container == 33 && runtime.events[0].value == 1);
    runtime.events.clear();
    set_value_throws = true;
    runtime.value_cancelled(value);
    set_value_throws = false;
    assert(runtime.events.size() == 1 && runtime.events[0].kind == BRT_EVENT_ANSWERED && runtime.events[0].value == 0);
    runtime.events.clear();
    runtime.nodes.pop_back();

    // A form's text field being edited: typing kept when the cursor moves off the field (with or
    // without the firmware's onDiscard), put back by Exit, which leaves the cursor on it.
    auto form = std::make_shared<BrtRuntime::Container>();
    form->kind = BrtRuntime::ContainerKind::List; form->id = 34; form->serial = 78;
    form->native = Shared(new int(0), [](void *p) { delete static_cast<int*>(p); });
    unsigned char name[288] = {0}, save_row = 0;
    editing_field = name;
    form->texts.push_back({name, 1, "draft", {}});
    form->order = {name, &save_row};
    runtime.nodes.push_back(form);
    runtime.profile = nls31;
    runtime.running = true;
    runtime.original_root_key = fake_root_key;
    const uint32_t thumb[5] = {2, 1, 0, 609, 0};
    for (int key : {KEY_MOVE, KEY_LEAVE, KEY_EXIT}) {
        form->texts[0].value = "draft"; shown = "letter"; cursor = 0; name[0xa5] = 1;   // typed, not committed
        firmware_key = key;
        int before = discarded;
        BrtRuntime::root_key(form->native.get(), thumb);
        assert(discarded == before + (key == KEY_LEAVE ? 0 : 1));
        const char *expected = key == KEY_EXIT ? "draft" : "letter";
        assert(shown == expected);                                                   // displayed
        assert(brt_text_value(&runtime, 34, 1, buffer, sizeof buffer) == static_cast<int>(std::strlen(expected)) &&
               !std::strcmp(buffer, expected));                                      // what save reads
    }
    assert(runtime.events.empty());                                                  // not reported
    runtime.running = false;
    runtime.nodes.pop_back();
    runtime.libraries[0] = nullptr;
    BrtRuntime::instance = nullptr;
    // The value dialog's setter falls back to the non-const name (exported with -rdynamic).
    assert(BrtRuntime::value_setter(dlopen(nullptr, RTLD_NOW)) == fake_set_value);
    puts("native widget tests passed");
}
''')
            subprocess.run(['g++', '-std=c++17', '-O2', '-Wno-subobject-linkage',
                            '-I' + str(sdk), str(source), str(sdk / 'native_keys.cpp'),
                            '-rdynamic', '-ldl', '-pthread', '-o', str(binary)], check=True)
            result = subprocess.run([str(binary)], capture_output=True, text=True, timeout=10)
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertIn('native widget tests passed', result.stdout)


if __name__ == '__main__':
    unittest.main()
