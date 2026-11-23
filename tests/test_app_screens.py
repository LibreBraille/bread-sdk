"""The SDK's event queue and screen stack (app.c) over a fake native runtime.

Compiles the real app.c with stand-ins for the brt_* calls it makes here: containers with a
parent, which the fake refuses to destroy while a child still exists or to create twice, as the
native runtime does. Calls app.c makes that these cases never reach are left unresolved."""
from pathlib import Path
import os
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]

PROGRAM = r'''
#include "app.c"
#include <assert.h>

/* Fake containers: id -> parent (BRT_NO_PARENT for none); the root, 0, always exists. */
static struct { uint32_t id, parent; int can_back; } live[64];
static size_t live_count;
static int destroy_failures;
static const char *fake_error = "";
const char *brt_error(void) { return fake_error; }
static int find(uint32_t id) { for (size_t i = 0; i < live_count; i++) if (live[i].id == id) return (int)i; return -1; }
static int create(uint32_t id, uint32_t parent) {
    if (find(id) >= 0) { fake_error = "duplicate container id"; return -1; }
    live[live_count].id = id; live[live_count].parent = parent; live[live_count++].can_back = 0; return 0;
}
int brt_create_container(BrtRuntime *r, uint32_t id, uint32_t parent, const char *name) { (void)r; (void)name; return create(id, parent); }
int brt_create_value(BrtRuntime *r, uint32_t id, uint32_t parent, const char *l, const char *i, const char *c,
                     const char *x, unsigned f) { (void)r; (void)l; (void)i; (void)c; (void)x; (void)f; return create(id, parent); }
int brt_create_message(BrtRuntime *r, uint32_t id, uint32_t parent, const char *t, unsigned ms, int fb) {
    (void)r; (void)t; (void)ms; (void)fb; return create(id, parent);
}
int brt_show_container(BrtRuntime *r, uint32_t id) { (void)r; return find(id) >= 0 || id == 0 ? 0 : -1; }
int brt_destroy_container(BrtRuntime *r, uint32_t id) {
    (void)r; int i = find(id);
    if (i < 0) { fake_error = "unknown container id"; ++destroy_failures; return -1; }
    for (size_t j = 0; j < live_count; j++) if (live[j].parent == id) {
        fake_error = "a container with children cannot be destroyed"; ++destroy_failures; return -1;
    }
    live[i] = live[--live_count]; return 0;
}
int brt_set_can_back(BrtRuntime *r, uint32_t id, int on) {
    (void)r; int i = find(id); if (i < 0) { fake_error = "unknown container id"; return -1; }
    live[i].can_back = on; return 0;
}
/* bread_app_poll's calls: no input, no native events, a settled focused state. */
int brt_poll_input(BrtRuntime *r, int ms, BrtInput *in) { (void)r; (void)ms; (void)in; return 0; }
static BrtEvent queued_events[8]; static size_t queued_count;
int brt_poll_event(BrtRuntime *r, int ms, BrtEvent *e) {
    (void)r; (void)ms; if (!queued_count) return 0;
    *e = queued_events[0]; memmove(queued_events, queued_events + 1, --queued_count * sizeof *e); return 1;
}
int brt_state(BrtRuntime *r, BrtState *s) { (void)r; memset(s, 0, sizeof *s); s->focused = 1; s->root_current = 1; return 0; }

static BreadApp *fresh(void) {
    static BreadApp app;
    memset(&app, 0, sizeof app);
    app.native = (BrtRuntime *)1; app.widgets = 1; app.depth = 1;
    app.seen_focused = app.seen_root = 1;          /* matches brt_state: polls report no change */
    live_count = 0; destroy_failures = 0; queued_count = 0;
    return &app;
}

int main(void) {
    BreadEvent e;

    /* Events past the 64-event queue drop the oldest; the app keeps getting the newest, and new
       events keep arriving after it catches up (it used to fail every read from then on). */
    BreadApp *app = fresh();
    for (uint32_t row = 0; row < 70; row++) {
        BrtEvent in = { BRT_EVENT_ACTIVATED, 0, row, 0 };
        take(app, &in);
    }
    for (uint32_t row = 6; row < 70; row++) {
        assert(bread_app_event(app, &e) == 1);
        assert(e.kind == BREAD_EVENT_ACTIVATED && e.screen == 0 && e.row == row);
    }
    assert(bread_app_event(app, &e) == 0);
    { BrtEvent in = { BRT_EVENT_ACTIVATED, 0, 99, 0 }; take(app, &in); }
    assert(bread_app_event(app, &e) == 1 && e.row == 99);
    assert(bread_app_event(app, &e) == 0);

    /* A BREAD_SCREEN_MANUAL_BACK screen is parentless, so it must keep its Exit (can_back) for the
       app to get BACK; otherwise the firmware takes Exit there as leaving the app. A plain screen
       closes to its parent and needs no such setting; the root's own setting is left alone. */
    app = fresh();
    assert(bread_app_push(app, 10, 0) == 0);
    assert(live[find(10)].parent == 0 && !live[find(10)].can_back);
    assert(bread_app_push(app, 11, BREAD_SCREEN_MANUAL_BACK) == 0);
    assert(live[find(11)].parent == BRT_NO_PARENT && live[find(11)].can_back);
    assert(bread_app_top(app) == 11);
    assert(bread_app_pop(app, 11) == 0 && find(11) < 0 && bread_app_top(app) == 10);
    assert(bread_app_pop(app, 10) == 0 && live_count == 0 && destroy_failures == 0);

    /* Popping a screen with a value dialog over it releases the dialog before the screen (the
       native runtime refuses to destroy a container with children): nothing leaks and the id can
       be pushed again (it used to fail with "duplicate container id"). */
    app = fresh();
    assert(bread_app_push(app, 10, 0) == 0);
    assert(bread_app_value(app, 11, "Name", "", "OK", "Cancel", 0) == 0);
    assert(bread_app_pop(app, 10) == 0);
    assert(live_count == 0 && destroy_failures == 0 && app->answered_count == 0);
    assert(bread_app_push(app, 10, 0) == 0);
    assert(bread_app_pop(app, 10) == 0 && live_count == 0);

    /* An answered value dialog stays readable until the next poll... */
    assert(bread_app_push(app, 10, 0) == 0);
    assert(bread_app_value(app, 11, "Name", "", "OK", "Cancel", 0) == 0);
    queued_events[queued_count++] = (BrtEvent){ BRT_EVENT_ANSWERED, 11, 0, 1 };
    BrtInput input;
    assert(bread_app_poll(app, 0, &input) == 0);
    assert(bread_app_event(app, &e) == 1 && e.kind == BREAD_EVENT_ANSWERED && e.screen == 11);
    assert(bread_app_top(app) == 10 && find(11) >= 0 && app->answered_count == 1);
    /* ...but popping its parent before then releases it first, rather than leaking the parent. */
    assert(bread_app_pop(app, 10) == 0);
    assert(live_count == 0 && destroy_failures == 0 && app->answered_count == 0);
    assert(bread_app_push(app, 10, 0) == 0);
    /* Answered and left alone, it goes at the next poll. */
    assert(bread_app_value(app, 11, "Name", "", "OK", "Cancel", 0) == 0);
    queued_events[queued_count++] = (BrtEvent){ BRT_EVENT_ANSWERED, 11, 0, 1 };
    assert(bread_app_poll(app, 0, &input) == 0 && find(11) >= 0);
    assert(bread_app_poll(app, 0, &input) == 0 && find(11) < 0 && find(10) >= 0);
    while (bread_app_event(app, &e) == 1) {}

    /* A screen the native runtime will not destroy is reported, not ignored. */
    assert(bread_app_message(app, 12, "Saved", 0, 0) == 0);
    live[find(12)].parent = 0;                     /* a stand-in for a container that cannot go */
    create(13, 12);
    assert(bread_app_pop(app, 12) == -1 && !strcmp(bread_app_error(), "a container with children cannot be destroyed"));
    assert(bread_app_top(app) == 10);

    puts("app screen tests passed");
    return 0;
}
'''


@unittest.skipUnless(os.name == 'posix' and shutil.which('gcc') and shutil.which('nm'), 'requires Linux C toolchain')
class AppScreens(unittest.TestCase):
    def test_event_queue_and_screen_stack(self):
        sdk = ROOT / 'runtime/bread-app-runtime/source'
        with tempfile.TemporaryDirectory() as temporary:
            source = Path(temporary) / 'screens.c'
            binary = Path(temporary) / 'screens'
            source.write_text(PROGRAM)
            program = Path(temporary) / 'screens.o'
            subprocess.run(['gcc', '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-I' + str(sdk), '-c',
                            str(source), '-o', str(program)], check=True)
            # Every other native, view or translator call app.c makes aborts if a case reaches it.
            undefined = subprocess.run(['nm', '-u', str(program)], capture_output=True, text=True,
                                       check=True).stdout.split()
            stubs = Path(temporary) / 'stubs.c'
            stubs.write_text('#include <stdlib.h>\n' + ''.join(
                f'void {name}(void) {{ abort(); }}\n' for name in undefined
                if name.startswith(('brt_', 'bread_view_', 'bread_translation_'))))
            subprocess.run(['gcc', str(program), str(stubs), '-o', str(binary)], check=True)
            result = subprocess.run([str(binary)], capture_output=True, text=True, timeout=10)
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertIn('app screen tests passed', result.stdout)
            self.assertIn('dropping the oldest events', result.stderr)


if __name__ == '__main__':
    unittest.main()
