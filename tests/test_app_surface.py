"""A surface app's typing, frames, lost input and opt-in state changes (app.c) over a fake runtime.

Compiles the real app.c and view.c with stand-ins for the brt_* calls and the braille translator
they make here. The fake runtime hands app.c queued key inputs, each with the display serial it
was pressed on, and counts what it writes. Calls these cases never reach are left unresolved and
abort if reached."""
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

static const char *fake_error = "";
const char *brt_error(void) { return fake_error; }
/* State: focused on the root surface (id 0) unless a case changes it. */
static BrtState fake_state;
int brt_state(BrtRuntime *r, BrtState *s) { (void)r; *s = fake_state; return 0; }
/* Surface inputs, each with the display serial current when it was "pressed". */
static struct { BrtInput input; uint64_t frame; } keys[64];
static size_t key_count;
static uint64_t display_serial, polled_frame;
static void press(uint32_t value) {
    assert(key_count < 64);
    keys[key_count].input = (BrtInput){ .kind = BRT_INPUT_TEXT, .type = 1, .state = 1, .source = 1,
                                        .value = value, .focus_epoch = fake_state.focus_epoch };
    keys[key_count++].frame = display_serial;
}
int brt_poll_input(BrtRuntime *r, int ms, BrtInput *in) {
    (void)r; (void)ms; if (!key_count) return 0;
    *in = keys[0].input; polled_frame = keys[0].frame;
    memmove(keys, keys + 1, --key_count * sizeof *keys); return 1;
}
int brt_input_frame(BrtRuntime *r, uint64_t *frame) { (void)r; *frame = polled_frame; return 0; }
int brt_frame_serial(BrtRuntime *r, uint64_t *frame) { (void)r; *frame = display_serial; return 0; }
int brt_poll_event(BrtRuntime *r, int ms, BrtEvent *e) { (void)r; (void)ms; (void)e; return 0; }
static uint64_t native_lost, native_overflows;
int brt_lost(BrtRuntime *r, uint64_t *lost, uint64_t *overflows) {
    (void)r; *lost = native_lost; if (overflows) *overflows = native_overflows; return 0;
}
static uint32_t revision = 7;
int brt_translation_revision(BrtRuntime *r, uint32_t *out) { (void)r; *out = revision; return 0; }
static unsigned surface_set;
int brt_set_surface(BrtRuntime *r, const BrtSurfaceOptions *o) {
    (void)r; if (o->flags & ~127u) { fake_error = "invalid surface options"; return -1; }
    surface_set = o->flags; key_count = 0; return 0;
}
int brt_create_surface(BrtRuntime *r, uint32_t id, uint32_t parent, unsigned flags) { (void)r; (void)id; (void)parent; (void)flags; return 0; }
int brt_show_container(BrtRuntime *r, uint32_t id) { (void)r; (void)id; return 0; }
int brt_destroy_container(BrtRuntime *r, uint32_t id) { (void)r; (void)id; return 0; }
static uint8_t written[40]; static int writes;
int brt_surface_write(BrtRuntime *r, uint64_t lease, const uint8_t *cells, size_t width) {
    (void)r; (void)lease; memcpy(written, cells, width); ++writes; ++display_serial; return 1;
}
int brt_speak(BrtRuntime *r, uint64_t lease, const char *text) { (void)r; (void)lease; (void)text; return 1; }
/* The translator: each cell is a letter by its dots (dot 1 a, dots 1-2 b...), and the full cell
 * (dots 1-6) spells "ab". Forward: one cell per character, its code minus 'a' plus 1. */
int bread_translation_backward(BreadTranslation *t, unsigned dots, uint32_t *out, size_t cap) {
    (void)t; if (dots == 0x3f) { if (cap < 2) return -1; out[0] = 'a'; out[1] = 'b'; return 2; }
    if (dots == 0x3e) return 0;                  /* no text: the key is dropped */
    if (!cap) return -1;
    out[0] = 'a' + dots - 1; return 1;
}
static int cells_computer = -1; static size_t cells_count;
long bread_translation_backward_cells(BreadTranslation *t, const uint8_t *cells, size_t count, int computer,
                                      uint32_t *out, size_t cap) {
    (void)t; (void)cells; cells_computer = computer; cells_count = count;
    if (!count) return 0;
    static const uint32_t the[] = {'t', 'h', 'e'};
    if (cap >= 3) memcpy(out, the, sizeof the);
    return 3;
}
int bread_translation_forward(void *t, const char *text, int computer, unsigned char **cells, size_t *count) {
    (void)t; (void)computer; size_t n = strlen(text);
    *cells = malloc(n + 1); for (size_t i = 0; i < n; i++) (*cells)[i] = (unsigned char)(text[i] - 'a' + 1);
    *count = n; return 1;
}

static BreadApp *fresh(void) {
    static BreadApp app;
    if (app.view) bread_view_free(app.view);
    free(app.events);
    memset(&app, 0, sizeof app);
    memset(&fake_state, 0, sizeof fake_state);
    fake_state.focused = fake_state.root_current = fake_state.surface_current = 1; fake_state.current = 0;
    fake_state.focus_epoch = 3; fake_state.generation = 9;
    key_count = 0; display_serial = 0; native_lost = native_overflows = 0; writes = 0; revision = 7;
    app.native = (BrtRuntime *)1; app.depth = 1; app.width = 20; app.stack[0].flags = SURFACE_SCREEN;
    app.seen_focused = app.seen_root = app.seen_surface = 1; app.seen_epoch = 3;
    BreadViewBackend backend = {&app, translated, current, commit, announce};
    app.view = bread_view_new(&backend, 20); assert(app.view);
    return &app;
}
static BrtInput next(BreadApp *app) {
    BrtInput in; memset(&in, 0, sizeof in);
    assert(bread_app_poll(app, 0, &in) == 1); return in;
}
static void none(BreadApp *app) { BrtInput in; assert(bread_app_poll(app, 0, &in) == 0); }

int main(void) {
    BrtInput in;

    /* Typing is computer braille text by default; dot 8 and dot 7 alone are SELECT and
       BACKSPACE, a blank cell a space. A cell with the firmware's 0x10000 bit is the same cell,
       not an untranslated 0x128xx. */
    BreadApp *app = fresh();
    assert(bread_app_surface(app, 1, BRT_RAW_TERMINAL | BRT_EDITING) == 0);
    press(0x2801); press(0x12802); press(0x2880); press(0x12840); press(0x2800); press(0x10041);
    in = next(app); assert(in.kind == BRT_INPUT_TEXT && in.value == 'a');
    in = next(app); assert(in.kind == BRT_INPUT_TEXT && in.value == 'b');
    in = next(app); assert(in.kind == BRT_INPUT_COMMAND && in.command == BRT_COMMAND_SELECT);
    in = next(app); assert(in.kind == BRT_INPUT_COMMAND && in.command == BRT_COMMAND_BACKSPACE);
    in = next(app); assert(in.kind == BRT_INPUT_TEXT && in.value == ' ');
    in = next(app); assert(in.kind == BRT_INPUT_TEXT && in.value == 0x10041);   /* not a cell */
    none(app);

    /* BRT_RAW_CELLS: the cells themselves, dot 7 and dot 8 alone included. */
    assert(bread_app_surface(app, 1, BRT_RAW_TERMINAL | BRT_EDITING | BRT_RAW_CELLS) == 0);
    assert(surface_set == (BRT_RAW_TERMINAL | BRT_EDITING | BRT_RAW_CELLS));
    press(0x2801); press(0x12880); press(0x2840); press(0x2800);
    in = next(app); assert(in.kind == BRT_INPUT_TEXT && in.value == 0x2801);
    in = next(app); assert(in.kind == BRT_INPUT_TEXT && in.value == 0x2880);
    in = next(app); assert(in.kind == BRT_INPUT_TEXT && in.value == 0x2840);
    in = next(app); assert(in.kind == BRT_INPUT_TEXT && in.value == 0x2800);
    assert(bread_app_surface(app, 1, 128) == -1);

    /* A pushed surface types by its own flags, whatever the root's. */
    assert(bread_app_surface(app, 1, BRT_RAW_TERMINAL) == 0);
    assert(bread_app_push_surface(app, 5, 256) == -1 && !strcmp(bread_app_error(), "invalid surface flags"));
    assert(bread_app_push_surface(app, 5, BRT_RAW_CELLS | BRT_RECOVER_OVERFLOW) == 0);
    fake_state.current = 5; fake_state.root_current = 0; fake_state.focus_epoch = 4;
    in = next(app); assert(in.kind == BRT_INPUT_STATE);
    press(0x2801);
    in = next(app); assert(in.kind == BRT_INPUT_TEXT && in.value == 0x2801);
    assert(bread_app_pop(app, 5) == 0);
    fake_state.current = 0; fake_state.root_current = 1; fake_state.focus_epoch = 5;
    in = next(app); assert(in.kind == BRT_INPUT_STATE);
    press(0x2801);
    in = next(app); assert(in.kind == BRT_INPUT_TEXT && in.value == 'a');

    /* Frame serials: each input names the frame shown when it was pressed, a cell spelled with
       several characters names it for each, and a STATE names none. */
    app = fresh();
    display_serial = 4; press(0x2801);
    display_serial = 5; press(0x283f);
    display_serial = 6;
    in = next(app); assert(in.value == 'a' && bread_app_input_frame(app) == 4);
    in = next(app); assert(in.value == 'a' && bread_app_input_frame(app) == 5);
    in = next(app); assert(in.value == 'b' && bread_app_input_frame(app) == 5);
    assert(bread_app_frame_serial(app) == 6);
    fake_state.focus_epoch = 6;
    in = next(app); assert(in.kind == BRT_INPUT_STATE && bread_app_input_frame(app) == 0);

    /* Presenting counts frames; an unchanged frame is not written again and keeps its serial. */
    app = fresh();
    size_t extent, occupied;
    BreadAppFrame frame = {.text = "ab"};
    assert(bread_app_present(app, &frame, &extent, &occupied) == 1 && extent == 2 && writes == 1);
    assert(bread_app_frame_serial(app) == 1 && written[0] == 1 && written[1] == 2);
    assert(bread_app_present(app, &frame, &extent, &occupied) == 1 && writes == 1 && bread_app_frame_serial(app) == 1);
    frame.text = "ba";
    assert(bread_app_present(app, &frame, &extent, &occupied) == 1 && bread_app_frame_serial(app) == 2);
    /* A route pressed on frame 2, polled after frame 3 is shown, still names frame 2. */
    press(0); keys[0].input.kind = BRT_INPUT_ROUTE; keys[0].input.type = 2; keys[0].input.value = 1;
    frame.text = "abc";
    assert(bread_app_present(app, &frame, &extent, &occupied) == 1 && bread_app_frame_serial(app) == 3);
    in = next(app); assert(in.kind == BRT_INPUT_ROUTE && in.value == 1 && bread_app_input_frame(app) == 2);

    /* Text that can never be shown is -1 whatever the state, not "not now". */
    char *huge = malloc(65538); memset(huge, 'a', 65537); huge[65537] = 0;
    frame.text = huge;
    assert(bread_app_present(app, &frame, &extent, &occupied) == -1 && strstr(bread_app_error(), "65536"));
    huge[65536] = 0;                                 /* exactly the limit is accepted */
    fake_state.focused = 0;
    assert(bread_app_present(app, &frame, &extent, &occupied) == 0);
    free(huge);
    frame.text = "a\xff";
    assert(bread_app_present(app, &frame, &extent, &occupied) == -1 && strstr(bread_app_error(), "UTF-8"));
    frame.text = "\xed\xa0\x80";                     /* a surrogate */
    assert(bread_app_present(app, &frame, &extent, &occupied) == -1);
    frame.text = NULL;
    assert(bread_app_present(app, &frame, &extent, &occupied) == -1);
    frame.text = "a";
    assert(bread_app_present(app, &frame, &extent, &occupied) == 0);   /* not focused: not now */

    /* The translation revision reports a state change only once the app has asked for it. */
    app = fresh();
    revision = 8; none(app);
    uint32_t seen = 0;
    assert(bread_app_translation_revision(app, &seen) == 0 && seen == 8);
    none(app);
    revision = 9;
    in = next(app); assert(in.kind == BRT_INPUT_STATE);
    none(app);
    /* Unsettled, the change waits like any other. */
    revision = 10; fake_state.native_depth = 1;
    none(app);
    fake_state.native_depth = 0;
    in = next(app); assert(in.kind == BRT_INPUT_STATE);
    none(app);

    /* Lost input: the native count, and what app.c drops itself, since the app last asked. */
    app = fresh();
    assert(bread_app_lost(app) == 0);
    native_lost = 5;
    press(0x2801); keys[0].input.focus_epoch = 2;    /* pressed before a focus change */
    none(app);
    press(0x283e);                                   /* a cell with no text */
    none(app);
    assert(bread_app_lost(app) == 7 && bread_app_lost(app) == 0);
    /* The rest of a cell's text, and a key kept back while a native callback ran, are counted
       when bread_app_surface changes the view under them. */
    press(0x283f);
    in = next(app); assert(in.value == 'a');
    assert(bread_app_surface(app, 2, BRT_RAW_TERMINAL) == 0);
    assert(bread_app_lost(app) == 1);
    fake_state.native_depth = 1; press(0x2801);
    none(app);
    fake_state.native_depth = 0;
    assert(bread_app_surface(app, 3, BRT_RAW_TERMINAL) == 0);
    assert(bread_app_lost(app) == 1);
    /* The same view again changes nothing and loses nothing. */
    press(0x2801);
    assert(bread_app_surface(app, 3, BRT_RAW_TERMINAL) == 0);
    in = next(app); assert(in.value == 'a' && bread_app_lost(app) == 0);
    /* A key that arrives while the app is in the background is lost too. */
    fake_state.focused = 0; fake_state.focus_epoch = 4;
    in = next(app); assert(in.kind == BRT_INPUT_STATE);
    press(0x2801); keys[0].input.focus_epoch = 4;
    none(app);
    assert(bread_app_lost(app) == 1);

    /* A recovered overflow (BRT_RECOVER_OVERFLOW) is a state change; nothing else is lost twice. */
    app = fresh();
    native_overflows = 1; native_lost = 129;
    in = next(app); assert(in.kind == BRT_INPUT_STATE);
    none(app);
    assert(bread_app_lost(app) == 129);

    /* Back-translating cells uses the display table unless asked for computer braille, and a
       buffer too small names the size needed. */
    app = fresh();
    uint8_t cells[2] = {0x1e, 0x13}; uint32_t text[4];
    assert(bread_app_backtranslate_cells(app, cells, 2, 0, text, 4) == 3 && cells_computer == 0 && cells_count == 2);
    assert(text[0] == 't' && text[1] == 'h' && text[2] == 'e');
    assert(bread_app_backtranslate_cells(app, cells, 2, 5, text, 4) == 3 && cells_computer == 1);
    assert(bread_app_backtranslate_cells(app, cells, 2, 0, text, 2) == -1 && strstr(bread_app_error(), "needs 3"));
    assert(bread_app_backtranslate_cells(app, NULL, 0, 0, NULL, 0) == 0);
    assert(bread_app_backtranslate_cells(app, NULL, 1, 0, text, 4) == -1);

    bread_view_free(app->view); app->view = NULL; free(app->events); app->events = NULL;
    puts("app surface tests passed");
    return 0;
}
'''


@unittest.skipUnless(os.name == 'posix' and shutil.which('gcc') and shutil.which('nm'), 'requires Linux C toolchain')
class AppSurface(unittest.TestCase):
    def test_typing_frames_lost_input_and_state_changes(self):
        sdk = ROOT / 'runtime/source'
        with tempfile.TemporaryDirectory() as temporary:
            temporary = Path(temporary)
            source, binary = temporary / 'surface.c', temporary / 'surface'
            source.write_text(PROGRAM)
            objects = []
            for name, path in (('surface.o', source), ('view.o', sdk / 'view.c')):
                objects.append(temporary / name)
                subprocess.run(['gcc', '-std=gnu11', '-Wall', '-Wextra', '-Werror', *sanitizers.flags(),
                                '-I' + str(sdk), '-c', str(path), '-o', str(objects[-1])], check=True)
            undefined = subprocess.run(['nm', '-u', str(objects[0])], capture_output=True, text=True,
                                       check=True).stdout.split()
            stubs = temporary / 'stubs.c'
            stubs.write_text('#include <stdlib.h>\n' + ''.join(
                f'void {name}(void) {{ abort(); }}\n' for name in undefined
                if name.startswith(('brt_', 'bread_translation_', 'bread_picker_', 'bread_device_'))))
            subprocess.run(['gcc', *sanitizers.flags(), *map(str, objects), str(stubs), '-o', str(binary)], check=True)
            result = subprocess.run([str(binary)], capture_output=True, text=True, timeout=60,
                                    env=sanitizers.ENVIRONMENT)
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertIn('app surface tests passed', result.stdout)


if __name__ == '__main__':
    unittest.main()
