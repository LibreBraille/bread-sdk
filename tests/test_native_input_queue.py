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
        sdk = ROOT / 'runtime/bread-app-runtime/source'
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


@unittest.skipUnless(os.name == 'posix' and shutil.which('g++') and shutil.which('gcc'),
                     'requires Linux C/C++ toolchain')
class NativeFocusArguments(unittest.TestCase):
    """Baker's launch argument through the firmware's own onFocusGetWithArgument slot.

    tests/runtime-focus-arguments.cpp fakes PlatformBaseApp's primary, key and
    focus vtables and BaseApp::onResumeEvent for every pinned profile."""
    @classmethod
    def setUpClass(cls):
        sdk = ROOT / 'runtime/bread-app-runtime/source'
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
