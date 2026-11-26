"""Exercise the native surface queue without loading firmware libraries."""
from pathlib import Path
import os
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


@unittest.skipUnless(os.name == 'posix' and shutil.which('g++'), 'requires Linux C++ toolchain')
class NativeInputQueue(unittest.TestCase):
    def test_overflow_fails_closed_until_runtime_restart(self):
        sdk = ROOT / 'runtime/source'
        with tempfile.TemporaryDirectory() as temporary:
            source = Path(temporary) / 'queue.cpp'
            binary = Path(temporary) / 'queue'
            source.write_text(r'''
#include "native_runtime.cpp"
#include <cassert>
#include <cstring>
static bool dispatch(void *) { return false; }
int main() {
    BrtRuntime runtime;
    runtime.surface = runtime.focused = runtime.running = true;
    runtime.surface_flags = BRT_RAW_TERMINAL;
    runtime.dispatch = dispatch;
    uint32_t event[5] = {1, 1, 0, 'a', 1};
    for (int i = 0; i < 128; ++i) assert(runtime.surface_key(event, runtime.surface_flags));
    event[3] = 'b';
    assert(runtime.surface_key(event, runtime.surface_flags)); // Never leak a rejected key into native fallback.
    BrtInput input{};
    assert(brt_poll_input(&runtime, 0, &input) == -1);
    assert(strstr(brt_error(), "overflow"));
    event[3] = '\n';
    assert(runtime.surface_key(event, runtime.surface_flags));
    assert(brt_poll_input(&runtime, 0, &input) == -1);
    uint32_t row;
    assert(brt_poll(&runtime, 0, &row) == -1); // BreadApp may have locally queued text.
    BrtSurfaceOptions options{BRT_RAW_TERMINAL};
    assert(!brt_set_surface(&runtime, &options));
    assert(brt_poll_input(&runtime, 0, &input) == -1);
    assert(runtime.inputs.empty());
}
''')
            subprocess.run(['g++', '-std=c++17', '-O2', '-Wno-subobject-linkage',
                            '-I' + str(sdk), str(source), str(sdk / 'native_keys.cpp'),
                            '-ldl', '-pthread', '-o', str(binary)], check=True)
            result = subprocess.run([str(binary)], capture_output=True, text=True, timeout=10)
            self.assertEqual(result.returncode, 0, result.stderr)

    def run_program(self, body):
        sdk = ROOT / 'runtime/source'
        with tempfile.TemporaryDirectory() as temporary:
            source = Path(temporary) / 'queue.cpp'
            binary = Path(temporary) / 'queue'
            source.write_text(PRELUDE + body)
            subprocess.run(['g++', '-std=c++17', '-O2', '-Wall', '-Wextra', '-Werror', '-Wno-subobject-linkage',
                            '-I' + str(sdk), str(source), str(sdk / 'native_keys.cpp'),
                            '-ldl', '-pthread', '-o', str(binary)], check=True)
            result = subprocess.run([str(binary)], capture_output=True, text=True, timeout=10)
            self.assertEqual(result.returncode, 0, result.stderr)

    def test_inputs_carry_the_display_serial_they_were_pressed_on(self):
        self.run_program(r'''
int main() {
    BrtRuntime runtime; surface(runtime, BRT_RAW_TERMINAL);
    uint64_t frame = 9;
    assert(!brt_frame_serial(&runtime, &frame) && frame == 0);
    assert(!brt_input_frame(&runtime, &frame) && frame == 0);
    uint32_t event[5] = {1, 1, 0, 'a', 1};
    runtime.display_serial = 4; assert(runtime.surface_key(event, runtime.surface_flags));
    runtime.display_serial = 5; assert(runtime.surface_key(event, runtime.surface_flags));
    runtime.display_serial = 6;
    BrtInput input{};
    assert(brt_poll_input(&runtime, 0, &input) == 1 && !brt_input_frame(&runtime, &frame) && frame == 4);
    assert(brt_poll_input(&runtime, 0, &input) == 1 && !brt_input_frame(&runtime, &frame) && frame == 5);
    assert(!brt_frame_serial(&runtime, &frame) && frame == 6);
    // A queue discarded by a surface change takes its frames with it.
    assert(runtime.surface_key(event, runtime.surface_flags) && runtime.surface_key(event, runtime.surface_flags));
    BrtSurfaceOptions options{BRT_RAW_TERMINAL | BRT_EDITING};
    assert(!brt_set_surface(&runtime, &options));
    assert(runtime.inputs.empty() && runtime.input_frames.empty());
}
''')

    def test_edit_keys_keep_editor_bindings_raw_and_input_command_names_them(self):
        self.run_program(r'''
static BrtInput classify(BrtRuntime &runtime, unsigned flags, uint32_t code) {
    uint32_t event[5] = {2, 255, 7, code, 3};
    runtime.inputs.clear(); runtime.input_frames.clear();
    if (!runtime.surface_key(event, flags)) return BrtInput{};   // left to the firmware
    BrtInput input{};
    assert(brt_poll_input(&runtime, 0, &input) == 1);
    return input;
}
int main() {
    BrtRuntime runtime; surface(runtime, 0);
    runtime.combination_ctor = copy_event; runtime.combination_destroy = no_destroy; runtime.command = keymap;
    const unsigned editing = BRT_EDITING | BRT_RAW_TERMINAL;
    // A word move EditPrompt binds, which Container binds to NextLine: NEXT as before ...
    BrtInput input = classify(runtime, editing, WORD);
    assert(input.kind == BRT_INPUT_COMMAND && input.command == BRT_COMMAND_NEXT && input.value == WORD);
    // ... RAW with BRT_EDIT_KEYS, still carrying its code and event words ...
    input = classify(runtime, editing | BRT_EDIT_KEYS, WORD);
    assert(input.kind == BRT_INPUT_RAW && input.value == WORD && input.type == 2 && input.state == 255 &&
           input.aux == 7 && input.source == 3);
    // ... and left to the firmware without BRT_RAW_TERMINAL.
    assert(classify(runtime, BRT_EDITING | BRT_EDIT_KEYS, WORD).kind == 0);
    // Keys EditPrompt does not bind, and its mapped editing keys, are unchanged.
    input = classify(runtime, editing | BRT_EDIT_KEYS, LINE);
    assert(input.kind == BRT_INPUT_COMMAND && input.command == BRT_COMMAND_NEXT);
    input = classify(runtime, editing | BRT_EDIT_KEYS, BACK);
    assert(input.kind == BRT_INPUT_COMMAND && input.command == BRT_COMMAND_BACKSPACE);
    // Without BRT_EDITING the flag does nothing.
    input = classify(runtime, BRT_RAW_TERMINAL | BRT_EDIT_KEYS, WORD);
    assert(input.kind == BRT_INPUT_COMMAND && input.command == BRT_COMMAND_NEXT);

    // brt_input_command resolves the input as it arrived, all five words.
    input = classify(runtime, editing | BRT_EDIT_KEYS, WORD);
    char name[32];
    assert(brt_input_command(&runtime, &input, "EditPrompt", name, sizeof name) == 1 && !std::strcmp(name, "NextWord"));
    assert(seen[0] == 2 && seen[1] == 255 && seen[2] == 7 && seen[3] == WORD && seen[4] == 3);
    assert(brt_input_command(&runtime, &input, "Container", name, sizeof name) == 1 && !std::strcmp(name, "NextLine"));
    assert(brt_input_command(&runtime, &input, "Prompt", name, sizeof name) == 0 && !*name);
    // brt_key_command synthesizes aux 0 and source 1.
    assert(brt_key_command(&runtime, WORD, "EditPrompt", name, sizeof name) == 1 && seen[2] == 0 && seen[4] == 1);
    BrtInput text{}; text.kind = BRT_INPUT_TEXT; text.type = 1; text.state = 1; text.value = 'a';
    assert(brt_input_command(&runtime, &text, "EditPrompt", name, sizeof name) == -1);
    BrtInput state{}; state.kind = BRT_INPUT_RAW;
    assert(brt_input_command(&runtime, &state, "EditPrompt", name, sizeof name) == -1);
}
''')


PRELUDE = r'''
#include "native_runtime.cpp"
#include <cassert>
#include <cstring>
static bool dispatch(void *) { return false; }
static void surface(BrtRuntime &runtime, unsigned flags) {
    runtime.surface = runtime.focused = runtime.running = true;
    runtime.surface_flags = flags;
    runtime.dispatch = dispatch;
}
/* A fake keymap over a KeyCombinationEvent that is a copy of the event's five words. */
enum : uint32_t { WORD = 0xF801, LINE = 0xF802, BACK = 0xF840 };
static uint32_t seen[5];
[[maybe_unused]] static void copy_event(void *combo, const void *event) { std::memcpy(combo, event, 20); }
[[maybe_unused]] static void no_destroy(void *) {}
[[maybe_unused]] static int keymap(void *, const void *combo, const char *context, char *out, size_t size) {
    std::memcpy(seen, combo, sizeof seen);
    const char *name = "";
    if (!std::strcmp(context, "EditPrompt")) name = seen[3] == WORD ? "NextWord" : seen[3] == BACK ? "BackSpace" : "";
    else if (!std::strcmp(context, "Container")) name = seen[3] == WORD || seen[3] == LINE ? "NextLine" : "";
    std::snprintf(out, size, "%s", name);
    return *name ? 1 : 0;
}
'''


@unittest.skipUnless(os.name == 'posix' and shutil.which('g++') and shutil.which('gcc'),
                     'requires Linux C/C++ toolchain')
class NativeFocusArguments(unittest.TestCase):
    """Baker's launch argument through the firmware's own onFocusGetWithArgument slot.

    tests/runtime-focus-arguments.cpp fakes PlatformBaseApp's primary, key and
    focus vtables and BaseApp::onResumeEvent for every pinned profile."""
    @classmethod
    def setUpClass(cls):
        sdk = ROOT / 'runtime/source'
        cls.work = tempfile.TemporaryDirectory(prefix='focus-arguments-')
        cls.addClassCleanup(cls.work.cleanup)
        work = Path(cls.work.name)
        app = work / 'app.o'
        subprocess.run(['gcc', '-std=gnu11', '-O2', '-Wall', '-Wextra', '-Werror', '-I' + str(sdk),
                        '-c', str(ROOT / 'tests/runtime-focus-arguments-app.c'), '-o', str(app)], check=True)
        cls.binary = work / 'focus-arguments'
        subprocess.run(['g++', '-std=c++17', '-O2', '-Wall', '-Wextra', '-Werror', '-Wno-subobject-linkage',
                        '-I' + str(sdk), str(ROOT / 'tests/runtime-focus-arguments.cpp'),
                        str(sdk / 'native_keys.cpp'), str(app), '-rdynamic', '-ldl', '-pthread',
                        '-o', str(cls.binary)], check=True)

    def group(self, name):
        result = subprocess.run([str(self.binary), name], capture_output=True, text=True, timeout=10)
        self.assertEqual(result.returncode, 0, result.stderr)
        return result

    def test_argument_reaches_app_through_native_focus_handler(self):
        # content="<path>" parsed by the (fake) firmware -> bread_app_argument 1/unquoted;
        # unknown key 0; original onFocusGet called, BaseApp::onFocusGetWithArgument not;
        # a plain resume or a pause leaves no arguments.
        self.group('focus')

    def test_argument_waits_for_native_dialog_and_survives_nested_resume(self):
        # Relaunch while a native dialog is current: delivered at the STATE when it
        # returns to the root, not at a later round trip; nested resume keeps the
        # newer arguments; quoted values keep spaces.
        self.group('delivery')

    def test_argument_reaches_app_on_its_pushed_screens_once(self):
        # Launched while a pushed surface or widget list is current, the argument is delivered
        # with that focus change. It is held only while a firmware screen that is not the app's
        # is current, delivered once the app's own list is current again, and never delivered
        # again on return to root.
        self.group('screens')

    def test_oversized_arguments_record_nothing(self):
        result = self.group('limits')
        self.assertIn('focus arguments rejected', result.stderr)

    def test_small_capacity_reports_needed_size(self):
        self.group('capacity')

    def test_unexpected_primary_vtable_fails_closed(self):
        self.group('mismatch')
