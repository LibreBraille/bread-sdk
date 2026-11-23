"""AddressSanitizer, UBSan and LeakSanitizer for host-compiled C test programs, when available.

flags() gives the compiler flags (empty if the host gcc cannot build and run a sanitized
program) and ENVIRONMENT the settings to run one with: any error, a leak included, fails it."""
import functools
import os
from pathlib import Path
import shutil
import subprocess
import tempfile

ENVIRONMENT = dict(os.environ, ASAN_OPTIONS='detect_leaks=1:abort_on_error=0:exitcode=99',
                   UBSAN_OPTIONS='halt_on_error=1:print_stacktrace=1:exitcode=99')
FLAGS = ['-g', '-fsanitize=address,undefined', '-fno-sanitize-recover=all', '-fno-omit-frame-pointer']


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
