"""Build link-only ARM import libraries for glibc's pre-2.34 split ABI.

These files are never runtime payloads. Their SONAME/versioned exports tell
the linker which real firmware library supplies each function. Trap bodies
make accidental execution fail immediately. No vendor library is a build input.
"""
import argparse
from pathlib import Path
import subprocess

EXPORTS = {
    'libdl.so.2': 'dlopen dlclose dlsym dlerror dladdr dladdr1',
    'libpthread.so.0': ('pthread_create pthread_attr_setstacksize pthread_attr_setdetachstate '
                        'pthread_attr_destroy pthread_attr_init pthread_mutex_lock pthread_mutex_trylock '
                        'pthread_mutex_unlock pthread_self'),
}

def build(output):
    output = Path(output)
    output.mkdir(parents=True, exist_ok=True)
    for soname, names in EXPORTS.items():
        source = output / (soname + '.c')
        version = output / (soname + '.map')
        source.write_text('\n'.join('void ' + name + '(void) { __builtin_trap(); }' for name in names.split()) + '\n')
        version.write_text('GLIBC_2.4 { global: ' + '; '.join(names.split()) + '; local: *; };\n')
        subprocess.run(['arm-linux-gnueabihf-gcc', '-shared', '-nostdlib', '-fPIC',
                        '-mcpu=cortex-a5', '-mfpu=vfpv3-d16', '-mfloat-abi=hard',
                        '-Wl,-soname,' + soname, '-Wl,--version-script=' + str(version),
                        str(source), '-o', str(output / soname)], check=True)

if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('output', type=Path)
    try:
        build(parser.parse_args().output)
    except subprocess.CalledProcessError as error:
        raise SystemExit(error.returncode) from None
