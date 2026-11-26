"""The file helpers and the file picker (picker.c, through app.c) over a fake native runtime.

Compiles the real app.c and picker.c (with BREAD_PICKER_TESTING) and a fake platform over a real
temporary directory tree: the firmware's rules fall back on picker.c's own, and a fake translator
gives the English texts of the firmware's message ids. Native calls these cases never reach are
left unresolved and abort."""
from pathlib import Path
import os
import shutil
import subprocess
import tempfile
import unittest

import sanitizers

ROOT = Path(__file__).resolve().parents[1]

PROGRAM = r'''
#include "app.c"
#include <assert.h>
#include <sys/stat.h>

static const char *fake_error = "";
const char *brt_error(void) { return fake_error; }

/* The fake platform: the firmware's name check answers FAKE_NAME (-1: unavailable). */
static int fake_name = -1;
static int fake_name_check(void *user, const char *name) { (void)user; (void)name; return fake_name; }
static BreadPickPlatform platform;
static char root[512];

static BreadApp *fresh(void) {
    static BreadApp app;
    free(app.events);
    memset(&app, 0, sizeof app);
    app.native = (BrtRuntime *)1; app.widgets = 1; app.depth = 1;
    app.seen_focused = app.seen_root = 1;
    return &app;
}

static void names(void) {
    static const struct { const char *name; int expected; } vectors[] = {
        {"", BREAD_NAME_EMPTY}, {" ", BREAD_NAME_EMPTY}, {"\t ", BREAD_NAME_EMPTY},
        {"...", BREAD_NAME_INVALID}, {".", BREAD_NAME_INVALID}, {"..", BREAD_NAME_INVALID},
        {"con", BREAD_NAME_INVALID}, {"CON.txt", BREAD_NAME_INVALID}, {" Con .txt", BREAD_NAME_INVALID},
        {"con.backup.txt", BREAD_NAME_OK}, {"a?b", BREAD_NAME_INVALID_CHARACTER},
        {"a/b", BREAD_NAME_INVALID_CHARACTER}, {"a<b", BREAD_NAME_INVALID_CHARACTER},
        {"x*y", BREAD_NAME_INVALID_CHARACTER}, {"a\\b", BREAD_NAME_INVALID_CHARACTER},
        {"\"q\"", BREAD_NAME_INVALID_CHARACTER}, {"lpt9", BREAD_NAME_INVALID}, {"lpt10", BREAD_NAME_OK},
        {"COM1.brf", BREAD_NAME_INVALID}, {"nul", BREAD_NAME_INVALID}, {"name.", BREAD_NAME_OK},
        {".hidden", BREAD_NAME_INVALID}, {".txt", BREAD_NAME_INVALID}, {"ok name.txt", BREAD_NAME_OK},
        {"a.txt", BREAD_NAME_OK}, {"\xff\xfe.txt", BREAD_NAME_OK},
    };
    for (size_t i = 0; i < sizeof vectors / sizeof *vectors; i++) {
        int got = bread_picker_name_rule(vectors[i].name);
        if (got != vectors[i].expected) { fprintf(stderr, "name %s: %d\n", vectors[i].name, got); assert(0); }
    }
    BreadApp *app = fresh();
    /* Without the firmware's check (-1), the built-in rules; with it, its answer. */
    fake_name = -1;
    assert(bread_app_file_name(app, "con") == BREAD_NAME_INVALID && bread_app_file_name(app, "a b.txt") == BREAD_NAME_OK);
    fake_name = BREAD_NAME_INVALID_CHARACTER;
    assert(bread_app_file_name(app, "a b.txt") == BREAD_NAME_INVALID_CHARACTER);
    fake_name = -1;
    assert(bread_app_file_name(app, NULL) == -1 && !strcmp(bread_app_error(), "invalid file name"));
    assert(bread_app_file_name(NULL, "a") == -1);
}

int main(int argc, char **argv) {
    assert(argc == 2);
    snprintf(root, sizeof root, "%s", argv[1]);
    platform.name_check = fake_name_check;
    bread_picker_test_platform = &platform;
    names();
    puts("app picker tests passed");
    return 0;
}
'''


@unittest.skipUnless(os.name == 'posix' and shutil.which('gcc') and shutil.which('nm'), 'requires Linux C toolchain')
class AppPicker(unittest.TestCase):
    def test_file_helpers_and_picker(self):
        sdk = ROOT / 'runtime/source'
        with tempfile.TemporaryDirectory() as temporary:
            temporary = Path(temporary)
            flags = ['-std=gnu11', '-Wall', '-Wextra', '-Werror', *sanitizers.flags(), '-I' + str(sdk),
                     '-DBREAD_PICKER_TESTING']
            source, binary = temporary / 'picker-test.c', temporary / 'picker-test'
            source.write_text(PROGRAM)
            objects = [temporary / 'picker-test.o', temporary / 'picker.o']
            subprocess.run(['gcc', *flags, '-c', str(source), '-o', str(objects[0])], check=True)
            subprocess.run(['gcc', *flags, '-c', str(sdk / 'picker.c'), '-o', str(objects[1])], check=True)
            undefined = set()
            for path in objects:
                undefined |= set(subprocess.run(['nm', '-u', str(path)], capture_output=True, text=True,
                                                check=True).stdout.split())
            defined = set()
            for path in objects:
                defined |= {line.split()[-1] for line in subprocess.run(['nm', '--defined-only', str(path)],
                            capture_output=True, text=True, check=True).stdout.splitlines() if line.strip()}
            stubs = temporary / 'stubs.c'
            stubs.write_text('#include <stdlib.h>\n' + ''.join(
                f'void {name}(void) {{ abort(); }}\n' for name in sorted(undefined - defined)
                if name.startswith(('brt_', 'bread_view_', 'bread_text_', 'bread_translation_'))))
            subprocess.run(['gcc', *sanitizers.flags(), *map(str, objects), str(stubs), '-o', str(binary)],
                           check=True)
            tree = temporary / 'tree'
            tree.mkdir()
            result = subprocess.run([str(binary), str(tree)], capture_output=True, text=True, timeout=300,
                                    env=sanitizers.ENVIRONMENT)
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertIn('app picker tests passed', result.stdout)


if __name__ == '__main__':
    unittest.main()
