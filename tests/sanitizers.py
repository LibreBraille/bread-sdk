"""AddressSanitizer, UBSan and LeakSanitizer for host-compiled C test programs, when available.

flags() gives the compiler flags (empty if the host gcc cannot build and run a sanitized
program) and ENVIRONMENT the settings to run one with: any error, a leak included, fails it.
thread_flags() and THREAD_ENVIRONMENT do the same for ThreadSanitizer (data races and lock-order
inversions), which cannot be combined with the others."""
import functools
import os
from pathlib import Path
import shutil
import subprocess
import tempfile

ENVIRONMENT = dict(os.environ, ASAN_OPTIONS='detect_leaks=1:abort_on_error=0:exitcode=99',
                   UBSAN_OPTIONS='halt_on_error=1:print_stacktrace=1:exitcode=99')
FLAGS = ['-g', '-fsanitize=address,undefined', '-fno-sanitize-recover=all', '-fno-omit-frame-pointer']


THREAD_ENVIRONMENT = dict(os.environ, TSAN_OPTIONS='halt_on_error=1:exitcode=66:second_deadlock_stack=1')


@functools.lru_cache(maxsize=None)
def thread_flags():
    """ThreadSanitizer's flags for a host C++ program, empty if the host g++ cannot build and run one
    (it also reports lock-order inversions, which is what the runtime's locks are checked for)."""
    if os.name != 'posix' or not shutil.which('g++'):
        return []
    flags = ['-g', '-fsanitize=thread']
    with tempfile.TemporaryDirectory() as temporary:
        source, binary = Path(temporary) / 'probe.cpp', Path(temporary) / 'probe'
        source.write_text('#include <mutex>\n#include <thread>\nint main() { std::mutex m; int n = 0;\n'
                          'std::thread t([&] { std::lock_guard<std::mutex> l(m); ++n; }); t.join(); return n - 1; }\n')
        try:
            subprocess.run(['g++', *flags, '-pthread', str(source), '-o', str(binary)], check=True, capture_output=True)
            subprocess.run([str(binary)], check=True, capture_output=True, env=THREAD_ENVIRONMENT, timeout=30)
        except (subprocess.CalledProcessError, subprocess.TimeoutExpired, OSError):
            return []
    return flags


@functools.lru_cache(maxsize=None)
def flags():
    if os.name != 'posix' or not shutil.which('gcc'):
        return []
    with tempfile.TemporaryDirectory() as temporary:
        source, binary = Path(temporary) / 'probe.c', Path(temporary) / 'probe'
        source.write_text('#include <stdlib.h>\nint main(void) { free(malloc(1)); return 0; }\n')
        try:
            subprocess.run(['gcc', *FLAGS, str(source), '-o', str(binary)], check=True, capture_output=True)
            subprocess.run([str(binary)], check=True, capture_output=True, env=ENVIRONMENT, timeout=30)
        except (subprocess.CalledProcessError, subprocess.TimeoutExpired, OSError):
            return []
    return list(FLAGS)
