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
