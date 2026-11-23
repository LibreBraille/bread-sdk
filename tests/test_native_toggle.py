"""Exercise the native ToggleValuePrompt state machine without loading firmware libraries.

The real widget construction (dlsym of the firmware constructor, vtable clone, addPrompt)
needs the full firmware environment and is validated on the emulator/device. This checks the
host-testable half: that activating a toggle flips its state byte, rebuilds and refreshes the native
display content once, reports the row id like an action, and that brt_toggle_state reads it back; and
the live-update queue: updates apply immediately when no native callback is in flight, are queued
(and applied by a later flush) while one is, are validated when requested, and surface failures.
"""
from pathlib import Path
import os
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


@unittest.skipUnless(os.name == 'posix' and shutil.which('g++'), 'requires Linux C++ toolchain')
class NativeToggle(unittest.TestCase):
    def test_activation_flips_state_refreshes_and_reports(self):
        sdk = ROOT / 'runtime/bread-app-runtime/source'
        with tempfile.TemporaryDirectory() as temporary:
            source = Path(temporary) / 'toggle.cpp'
            binary = Path(temporary) / 'toggle'
            source.write_text(r'''
#include "native_runtime.cpp"
#include <cassert>
#include <cstring>
#include <vector>
#include <string>
static int refreshed, rebuilt, timers;
static std::string order;
static void fake_content(void *) { ++rebuilt; order += 'c'; }
static void fake_timer(void *) { ++timers; order += 't'; }
static void fake_refresh(void *) { ++refreshed; order += 'r'; }
int main() {
    const bread_native::Profile *profile = nullptr;
    for (const auto &candidate : bread_native::profiles)
        if (!std::strcmp(candidate.name, "nls-3.1")) profile = &candidate;
    assert(profile && profile->toggle_bytes == 208 && profile->toggle_value == 0x94 && profile->toggle_words == 29);
    const bread_native::Profile *classic = nullptr;
    for (const auto &candidate : bread_native::profiles)
        if (!std::strcmp(candidate.name, "braille-reader-2.6")) classic = &candidate;
    assert(classic && classic->toggle_bytes == 192 && classic->toggle_value == 0x80);
    // A firmware whose toggle ABI is not characterized must refuse, never guess.
    const bread_native::Profile *nls301 = nullptr;
    for (const auto &candidate : bread_native::profiles)
        if (!std::strcmp(candidate.name, "nls")) nls301 = &candidate;
    assert(nls301 && nls301->toggle_bytes == 192 && nls301->toggle_value == 0x80 && nls301->toggle_words == 28);
    /* Every widget field zero: what an uncharacterized firmware's profile looks like. */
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
    runtime.profile = profile;
    BrtRuntime::instance = &runtime;
    runtime.toggle_content = fake_content;
    runtime.toggle_audio_timer = fake_timer;
    runtime.toggle_refresh = fake_refresh;

    std::vector<unsigned char> object(profile->toggle_bytes, 0); // state byte starts off
    runtime.root_node().toggles.push_back({object.data(), 7});

    assert(BrtRuntime::toggle_activate(object.data()));          // off -> on
    assert(object[profile->toggle_value] == 1);
    assert(refreshed == 1 && rebuilt == 1 && timers == 1);
    assert(order == "ctr");                                      // native order: content, timer, display
    assert(runtime.events.size() == 1 && runtime.events[0].row == 7 && runtime.events[0].kind == BRT_EVENT_ACTIVATED);
    assert(brt_toggle_state(&runtime, 0, 7) == 1);

    assert(BrtRuntime::toggle_activate(object.data()));          // on -> off
    assert(object[profile->toggle_value] == 0);
    assert(refreshed == 2);
    assert(brt_toggle_state(&runtime, 0, 7) == 0);
    assert(runtime.events.size() == 2 && runtime.events[1].row == 7 && runtime.events[1].kind == BRT_EVENT_ACTIVATED);

    unsigned char stranger = 0;                                  // a prompt we do not own
    assert(!BrtRuntime::toggle_activate(&stranger));
    assert(runtime.events.size() == 2);
    assert(brt_toggle_state(&runtime, 0, 99) == -1);                // unknown id

    runtime.closing = true;                                      // closing suppresses activation
    assert(!BrtRuntime::toggle_activate(object.data()));
    runtime.closing = false;

    // Live updates: app-set state applies at once when no native callback is in flight.
    runtime.projected_containers[0].items = {{BrtRuntime::Kind::Toggle, 7, 0}};
    rebuilt = 0;
    assert(brt_set_toggle(&runtime, 0, 7, 1) == 0);
    assert(object[profile->toggle_value] == 1 && rebuilt == 1);
    assert(runtime.events.size() == 2);                       // not reported as an activation
    assert(brt_set_toggle(&runtime, 0, 7, 1) == 0 && rebuilt == 1); // no-op when unchanged

    runtime.native_depth = 1;                                    // a key is being dispatched
    assert(brt_set_toggle(&runtime, 0, 7, 0) == 1);                 // queued, not applied
    assert(object[profile->toggle_value] == 1 && brt_toggle_state(&runtime, 0, 7) == 1);
    runtime.native_depth = 0;
    assert(runtime.flush());                                     // what brt_poll does
    assert(object[profile->toggle_value] == 0 && rebuilt == 2);

    assert(brt_set_toggle(&runtime, 0, 99, 1) == -1);               // validated when requested
    assert(brt_set_label(&runtime, 0, 0, "x") == -1);               // no rows
    bool reported = false;
    try { runtime.enqueue([] { throw std::runtime_error("boom"); }); }
    catch (const std::exception &e) { reported = std::string(e.what()) == "live update failed: boom"; }
    assert(reported && runtime.pending.empty());

    runtime.profile = unknown;                                   // refuse, never guess
    assert(brt_add_toggle(&runtime, 0, 8, "x", "on", "off", 0) == -1);
    assert(std::string(brt_error()) == "toggle widget unavailable for this firmware profile");

    BrtRuntime::instance = nullptr;
    puts("native toggle tests passed");
}
''')
            subprocess.run(['g++', '-std=c++17', '-O2', '-Wno-subobject-linkage',
                            '-I' + str(sdk), str(source), str(sdk / 'native_keys.cpp'),
                            '-ldl', '-pthread', '-o', str(binary)], check=True)
            result = subprocess.run([str(binary)], capture_output=True, text=True, timeout=10)
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertIn('native toggle tests passed', result.stdout)


if __name__ == '__main__':
    unittest.main()
