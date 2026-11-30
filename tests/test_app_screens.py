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

import sanitizers

ROOT = Path(__file__).resolve().parents[1]

PROGRAM = r'''
#include "app.c"
#include <assert.h>
#include <poll.h>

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
int brt_create_doc(BrtRuntime *r, uint32_t id, uint32_t parent, unsigned flags) { (void)r; (void)flags; return create(id, parent); }
char *brt_doc_text(BrtRuntime *r, uint32_t id, size_t *size) {
    (void)r; if (find(id) < 0) { fake_error = "unknown container id"; return NULL; }
    char *text = malloc(6); memcpy(text, "hello", 6); if (size) *size = 5; return text;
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
static BrtEvent queued_events[256]; static size_t queued_count;
static void native(enum BrtEventKind kind, uint32_t container, uint32_t row) {
    assert(queued_count < 256); queued_events[queued_count++] = (BrtEvent){ kind, container, row, (int32_t)row };
}
static int event_calls, first_event_ms, fake_depth;   /* the wait of a poll's first brt_poll_event */
int brt_poll_event(BrtRuntime *r, int ms, BrtEvent *e) {
    (void)r; if (!event_calls++) first_event_ms = ms; if (!queued_count) return 0;
    *e = queued_events[0]; memmove(queued_events, queued_events + 1, --queued_count * sizeof *e); return 1;
}
int brt_state(BrtRuntime *r, BrtState *s) {
    (void)r; memset(s, 0, sizeof *s); s->focused = 1; s->root_current = 1; s->native_depth = (unsigned)fake_depth; return 0;
}
/* No descriptors, nothing due: the wait is until the runtime wakes. */
int brt_poll_fds(BrtRuntime *r, struct pollfd *fds, size_t cap, int *timeout_ms) { (void)r; (void)fds; (void)cap; *timeout_ms = -1; return 0; }
int brt_lost(BrtRuntime *r, uint64_t *lost, uint64_t *overflows) { (void)r; *lost = 0; if (overflows) *overflows = 0; return 0; }
static int opened_activity;
static char opened_name[128];
BrtRuntime *brt_open(const char *d, const char *n, int activity) {
    (void)d; opened_activity = activity; snprintf(opened_name, sizeof opened_name, "%s", n);
    fake_error = "no native runtime here"; return NULL;
}

static BreadApp *fresh(void) {
    static BreadApp app;
    free(app.events);
    memset(&app, 0, sizeof app);
    app.native = (BrtRuntime *)1; app.widgets = 1; app.depth = 1;
    app.seen_focused = app.seen_root = 1;          /* matches brt_state: polls report no change */
    live_count = 0; destroy_failures = 0; queued_count = 0; event_calls = 0; fake_depth = 0;
    return &app;
}

int main(void) {
    BreadEvent e;

    BrtInput input;
    /* A key held for later (the firmware was busy when it came) waits for nothing once the
       firmware has settled, as bread_app_poll_fds says; while a callback is still running, the
       wait is the caller's, which the runtime ends when the callback finishes. */
    BreadApp *app = fresh();
    app->has_queued = 1;
    assert(bread_app_poll(app, -1, &input) == 0 && first_event_ms == 0);
    app = fresh();
    app->has_queued = 1; fake_depth = 1;
    assert(bread_app_poll(app, -1, &input) == 0 && first_event_ms == -1);
    app = fresh();
    assert(bread_app_poll(app, -1, &input) == 0 && first_event_ms == 0);   /* after brt_poll_input's wait */

    /* Events reported during a firmware callback are taken at once (the answered dialog is off the
       stack) but handed out only once it has finished, when the firmware takes the app's speech
       and sounds again. Until then the wait is the runtime's, which it ends when the callback
       finishes; then nothing more is waited for. */
    app = fresh();
    assert(bread_app_value(app, 11, "Name", "", "OK", "Cancel", 0) == 0);
    native(BRT_EVENT_ANSWERED, 11, 1);
    fake_depth = 2;
    assert(bread_app_poll(app, 0, &input) == 0 && queued_count == 0 && bread_app_top(app) == 0);
    assert(bread_app_event(app, &e) == 0);
    struct pollfd fds[4]; int timeout = 5;
    assert(bread_app_poll_fds(app, fds, 4, &timeout) == 0 && timeout == -1);
    fake_depth = 0;
    assert(bread_app_poll_fds(app, fds, 4, &timeout) == 0 && timeout == 0);
    assert(bread_app_event(app, &e) == 1 && e.kind == BREAD_EVENT_ANSWERED && e.screen == 11);
    assert(bread_app_event(app, &e) == 0);
    assert(bread_app_poll_fds(app, fds, 4, &timeout) == 0 && timeout == -1);
    /* The answered dialog outlives the polls its held event waited through: it is destroyed at the
       first poll after the event was read. */
    app = fresh();
    assert(bread_app_value(app, 11, "Name", "", "OK", "Cancel", 0) == 0);
    native(BRT_EVENT_ANSWERED, 11, 1);
    fake_depth = 2;
    assert(bread_app_poll(app, 0, &input) == 0 && bread_app_event(app, &e) == 0);   /* read after each poll */
    assert(bread_app_poll(app, 0, &input) == 0 && bread_app_event(app, &e) == 0 && find(11) >= 0);
    fake_depth = 0;
    assert(bread_app_poll(app, 0, &input) == 0 && find(11) >= 0);
    assert(bread_app_event(app, &e) == 1 && e.kind == BREAD_EVENT_ANSWERED && find(11) >= 0);
    assert(bread_app_poll(app, 0, &input) == 0 && find(11) < 0 && destroy_failures == 0);

    /* More events than 64, none of them droppable: all are taken in one poll and arrive in order.
       Nothing is lost and reads never fail. */
    app = fresh();
    for (uint32_t row = 0; row < 70; row++) native(BRT_EVENT_ACTIVATED, 0, row);
    assert(bread_app_poll(app, 0, &input) == 0 && queued_count == 0);
    for (uint32_t row = 0; row < 70; row++) {
        assert(bread_app_event(app, &e) == 1);
        assert(e.kind == BREAD_EVENT_ACTIVATED && e.screen == 0 && e.row == row);
    }
    assert(bread_app_event(app, &e) == 0);

    /* 64 unread activations, then an answer: the answer is taken at once, so the answered dialog
       is off the stack and a screen pushed next goes over the root, not over the dead dialog. */
    app = fresh();
    assert(bread_app_value(app, 11, "Name", "", "OK", "Cancel", 0) == 0);
    for (uint32_t row = 0; row < 64; row++) native(BRT_EVENT_ACTIVATED, 0, row);
    native(BRT_EVENT_ANSWERED, 11, 1);
    assert(bread_app_poll(app, 0, &input) == 0 && queued_count == 0);
    assert(bread_app_top(app) == 0);
    assert(bread_app_push(app, 12, 0) == 0 && live[find(12)].parent == 0);
    for (uint32_t row = 0; row < 64; row++) assert(bread_app_event(app, &e) == 1 && e.kind == BREAD_EVENT_ACTIVATED);
    assert(bread_app_event(app, &e) == 1 && e.kind == BREAD_EVENT_ANSWERED && e.screen == 11);
    assert(bread_app_pop(app, 12) == 0 && destroy_failures == 0);
    assert(bread_app_poll(app, 0, &input) == 0 && live_count == 0);

    /* A screen's only cursor position survives a flood of keys: keys go first, and a cursor move
       is dropped only when a later one for the same screen is queued. */
    app = fresh();
    native(BRT_EVENT_FOCUSED, 0, 7);
    for (uint32_t i = 0; i < 100; i++) native(BRT_EVENT_KEY, 0, 1000 + i);
    assert(bread_app_poll(app, 0, &input) == 0);
    assert(bread_app_event(app, &e) == 1 && e.kind == BREAD_EVENT_FOCUSED && e.row == 7);
    for (uint32_t i = 37; i < 100; i++) assert(bread_app_event(app, &e) == 1 && e.kind == BREAD_EVENT_KEY && e.row == 1000 + i);
    assert(bread_app_event(app, &e) == 0);

    /* An autorepeat flood of keys after an answer: the oldest keys go, the answer stays (an app
       waiting for it would otherwise wait for good, its dialog already popped). */
    app = fresh();
    assert(bread_app_value(app, 11, "Name", "", "OK", "Cancel", 0) == 0);
    native(BRT_EVENT_ANSWERED, 11, 0);
    for (uint32_t i = 0; i < 100; i++) native(BRT_EVENT_KEY, 0, 1000 + i);
    assert(bread_app_poll(app, 0, &input) == 0 && queued_count == 0);
    assert(bread_app_event(app, &e) == 1 && e.kind == BREAD_EVENT_ANSWERED && e.screen == 11);
    for (uint32_t i = 37; i < 100; i++) assert(bread_app_event(app, &e) == 1 && e.kind == BREAD_EVENT_KEY && e.row == 1000 + i);
    assert(bread_app_event(app, &e) == 0);
    assert(bread_app_poll(app, 0, &input) == 0);    /* releases the answered dialog */

    /* A flood of cursor moves on one screen is one event: where the cursor is now. A move on
       another screen, or after another event, is its own. */
    app = fresh();
    assert(bread_app_push(app, 10, 0) == 0);
    for (uint32_t i = 0; i < 100; i++) native(BRT_EVENT_FOCUSED, 0, i);
    native(BRT_EVENT_FOCUSED, 10, 5);
    native(BRT_EVENT_ACTIVATED, 10, 5);
    native(BRT_EVENT_FOCUSED, 10, 6);
    assert(bread_app_poll(app, 0, &input) == 0);
    assert(bread_app_event(app, &e) == 1 && e.kind == BREAD_EVENT_FOCUSED && e.screen == 0 && e.row == 99);
    assert(bread_app_event(app, &e) == 1 && e.kind == BREAD_EVENT_FOCUSED && e.screen == 10 && e.row == 5);
    assert(bread_app_event(app, &e) == 1 && e.kind == BREAD_EVENT_ACTIVATED);
    assert(bread_app_event(app, &e) == 1 && e.kind == BREAD_EVENT_FOCUSED && e.row == 6);
    assert(bread_app_event(app, &e) == 0);
    assert(bread_app_pop(app, 10) == 0);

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

    /* A document goes over the top screen, with it as parent (the native document needs one), and
       its Exit arrives as BACK with the document still on top, for the app to pop. */
    app = fresh();
    assert(bread_app_push(app, 10, 0) == 0);
    assert(bread_app_doc(app, 30, 0) == 0 && live[find(30)].parent == 10 && bread_app_top(app) == 30);
    native(BRT_EVENT_EXIT, 30, 0);
    native(BRT_EVENT_MENU, 30, 0);
    assert(bread_app_poll(app, 0, &input) == 0);
    assert(bread_app_event(app, &e) == 1 && e.kind == BREAD_EVENT_BACK && e.screen == 30);
    assert(bread_app_event(app, &e) == 1 && e.kind == BREAD_EVENT_MENU && e.screen == 30);
    assert(bread_app_event(app, &e) == 0 && bread_app_top(app) == 30 && find(30) >= 0);
    /* CHANGED and CURSOR: cursor moves on one document are one event (the latest), not merged
       with a row's FOCUSED; each CHANGED is kept. */
    native(BRT_EVENT_CHANGED, 30, 0); queued_events[queued_count - 1].value = 1;
    native(BRT_EVENT_CURSOR, 30, 4); native(BRT_EVENT_CURSOR, 30, 7);
    native(BRT_EVENT_FOCUSED, 30, 2); native(BRT_EVENT_CURSOR, 30, 9);
    native(BRT_EVENT_CHANGED, 30, 0);
    assert(bread_app_poll(app, 0, &input) == 0);
    assert(bread_app_event(app, &e) == 1 && e.kind == BREAD_EVENT_CHANGED && e.screen == 30 && e.value == 1);
    assert(bread_app_event(app, &e) == 1 && e.kind == BREAD_EVENT_CURSOR && e.value == 7);
    assert(bread_app_event(app, &e) == 1 && e.kind == BREAD_EVENT_FOCUSED);
    assert(bread_app_event(app, &e) == 1 && e.kind == BREAD_EVENT_CURSOR && e.value == 9);
    assert(bread_app_event(app, &e) == 1 && e.kind == BREAD_EVENT_CHANGED && e.value == 0);
    assert(bread_app_event(app, &e) == 0);
    assert(BREAD_EVENT_CHANGED == 9 && BREAD_EVENT_CURSOR == 10 && BREAD_APP_ABI_VERSION == 2);
    assert(bread_app_doc(app, 30, 0) == -1);                    /* one screen per id */
    size_t length = 0; char *text = bread_app_doc_text(app, 30, &length);  /* the caller frees it */
    assert(text && length == 5 && !strcmp(text, "hello")); free(text);
    assert(!bread_app_doc_text(app, 31, &length) && !strcmp(bread_app_error(), "unknown container id"));
    assert(bread_app_pop(app, 30) == 0 && find(30) < 0 && bread_app_top(app) == 10);
    assert(bread_app_pop(app, 10) == 0 && live_count == 0 && destroy_failures == 0);

    /* Popping a screen with a value dialog over it releases the dialog before the screen (the
       native runtime refuses to destroy a container with children): nothing leaks and the id can
       be pushed again without a "duplicate container id" failure. */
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

    /* Two value dialogs, one over the other, both answered in the same poll: the next poll
       releases the inner one first, so neither leaks and both ids can be pushed again. */
    {
        BreadApp *nested = fresh();
        assert(bread_app_value(nested, 20, "Name", "", "OK", "Cancel", 0) == 0);
        assert(bread_app_value(nested, 21, "Again", "", "OK", "Cancel", 0) == 0);
        assert(live[find(21)].parent == 20);
        native(BRT_EVENT_ANSWERED, 21, 0);
        native(BRT_EVENT_ANSWERED, 20, 0);
        assert(bread_app_poll(nested, 0, &input) == 0 && nested->answered_count == 2);
        while (bread_app_event(nested, &e) == 1) {}
        assert(bread_app_poll(nested, 0, &input) == 0);
        assert(live_count == 0 && destroy_failures == 0 && nested->answered_count == 0);
        /* ...and popping the screen both were answered over, before the next poll, releases them
           deepest first too. */
        assert(bread_app_push(nested, 10, 0) == 0);
        assert(bread_app_value(nested, 20, "Name", "", "OK", "Cancel", 0) == 0);
        assert(bread_app_value(nested, 21, "Again", "", "OK", "Cancel", 0) == 0);
        native(BRT_EVENT_ANSWERED, 21, 0);
        native(BRT_EVENT_ANSWERED, 20, 0);
        assert(bread_app_poll(nested, 0, &input) == 0 && nested->answered_count == 2);
        while (bread_app_event(nested, &e) == 1) {}
        assert(bread_app_pop(nested, 10) == 0);
        assert(live_count == 0 && destroy_failures == 0 && nested->answered_count == 0);
    }
    app = fresh();
    assert(bread_app_push(app, 10, 0) == 0);

    /* A screen the native runtime will not destroy is reported, not ignored. */
    assert(bread_app_message(app, 12, "Saved", 0, 0) == 0);
    live[find(12)].parent = 0;                     /* a stand-in for a container that cannot go */
    create(13, 12);
    assert(bread_app_pop(app, 12) == -1 && !strcmp(bread_app_error(), "a container with children cannot be destroyed"));
    assert(bread_app_top(app) == 10);

    /* bread_app_open with activity 0 opens the number Baker passed in BREAD_ACTIVITY. */
    {
        BreadAppOptions options = {"notes", "com.humanware.app.notes", 0, 20, 0};
        const char *bads[] = {NULL, "", "0", "65536", "20x"};
        for (size_t i = 0; i < sizeof bads / sizeof *bads; i++) {
            const char *bad = bads[i];
            if (bad) setenv("BREAD_ACTIVITY", bad, 1); else unsetenv("BREAD_ACTIVITY");
            opened_activity = -1;
            assert(!bread_app_open(&options) && !strcmp(bread_app_error(), "invalid app metadata") && opened_activity == -1);
        }
        setenv("BREAD_ACTIVITY", "2000", 1);
        assert(!bread_app_open(&options) && opened_activity == 2000 && !getenv("BREAD_ACTIVITY"));
        /* A retry after a failed open still opens that number, though the variable is gone. */
        opened_activity = -1;
        assert(!bread_app_open(&options) && opened_activity == 2000 && !getenv("BREAD_ACTIVITY"));
        /* A new value replaces it, a bad one included. */
        setenv("BREAD_ACTIVITY", "2001", 1);
        assert(!bread_app_open(&options) && opened_activity == 2001);
        setenv("BREAD_ACTIVITY", "x", 1);
        opened_activity = -1;
        assert(!bread_app_open(&options) && !strcmp(bread_app_error(), "invalid app metadata") && opened_activity == -1);
        assert(!bread_app_open(&options) && opened_activity == -1);
        setenv("BREAD_ACTIVITY", "2000", 1);
        assert(!bread_app_open(&options) && opened_activity == 2000);
        options.activity = 1100;
        setenv("BREAD_ACTIVITY", "2000", 1);
        assert(!bread_app_open(&options) && opened_activity == 1100 && !getenv("BREAD_ACTIVITY"));
        /* Random values: only 1-65535 in decimal digits opens. */
        options.activity = 0;
        const char alphabet[] = "0123456789 +-x\t.";
        unsigned seed = 12345;
        for (int n = 0; n < 20000; n++) {
            char value[8];
            size_t length = ((seed = seed * 1103515245u + 12345u) >> 16) & 7, i;
            for (i = 0; i < length; i++) value[i] = alphabet[((seed = seed * 1103515245u + 12345u) >> 16) % (sizeof alphabet - 1)];
            value[length] = 0;
            unsigned long v = 0;
            int digits = length > 0;
            for (i = 0; i < length; i++)
                if (value[i] < '0' || value[i] > '9') digits = 0;
                else if (v <= 65535) v = v * 10 + (unsigned long)(value[i] - '0');
            setenv("BREAD_ACTIVITY", value, 1);
            opened_activity = -1;
            assert(!bread_app_open(&options) && !getenv("BREAD_ACTIVITY"));
            assert(opened_activity == (digits && v >= 1 && v <= 65535 ? (int)v : -1));
        }
    }
    /* A name or service left NULL or "" is the one bread-menu's launcher passed; both variables go,
     * as BREAD_ACTIVITY does. One given wins over the launcher's. */
    {
        BreadAppOptions options = {NULL, "", 0, 20, 0};
        setenv("BREAD_ACTIVITY", "2001", 1);
        assert(!bread_app_open(&options) && !strcmp(bread_app_error(), "invalid app metadata"));   /* no launcher */
        setenv("BREAD_ACTIVITY", "2001", 1); setenv("BREAD_APP_NAME", "notes (beta)", 1);
        setenv("BREAD_SERVICE", "com.humanware.app.notes", 1);
        opened_name[0] = 0;
        assert(!bread_app_open(&options) && !strcmp(opened_name, "notes (beta)"));
        assert(!getenv("BREAD_APP_NAME") && !getenv("BREAD_SERVICE") && !getenv("BREAD_ACTIVITY"));
        options.name = "mine";
        setenv("BREAD_ACTIVITY", "2001", 1); setenv("BREAD_APP_NAME", "notes", 1);
        setenv("BREAD_SERVICE", "com.humanware.app.notes", 1);
        assert(!bread_app_open(&options) && !strcmp(opened_name, "mine") && !getenv("BREAD_APP_NAME"));
    }

    puts("app screen tests passed");
    return 0;
}
'''


@unittest.skipUnless(os.name == 'posix' and shutil.which('gcc') and shutil.which('nm'), 'requires Linux C toolchain')
class AppScreens(unittest.TestCase):
    def test_event_queue_and_screen_stack(self):
        sdk = ROOT / 'runtime/source'
        with tempfile.TemporaryDirectory() as temporary:
            source = Path(temporary) / 'screens.c'
            binary = Path(temporary) / 'screens'
            source.write_text(PROGRAM)
            program = Path(temporary) / 'screens.o'
            subprocess.run(['gcc', '-std=gnu11', '-Wall', '-Wextra', '-Werror', *sanitizers.flags(), '-I' + str(sdk), '-c',
                            str(source), '-o', str(program)], check=True)
            # Every other native, view, text or translator call app.c makes aborts if a case reaches it.
            undefined = subprocess.run(['nm', '-u', str(program)], capture_output=True, text=True,
                                       check=True).stdout.split()
            stubs = Path(temporary) / 'stubs.c'
            stubs.write_text('#include <stdlib.h>\n' + ''.join(
                f'void {name}(void) {{ abort(); }}\n' for name in undefined
                if name.startswith(('brt_', 'bread_view_', 'bread_text_', 'bread_translation_', 'bread_picker_', 'bread_device_'))))
            subprocess.run(['gcc', *sanitizers.flags(), str(program), str(stubs), '-o', str(binary)], check=True)
            result = subprocess.run([str(binary)], capture_output=True, text=True, timeout=60,
                                    env=sanitizers.ENVIRONMENT)
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertIn('app screen tests passed', result.stdout)
            self.assertIn('dropping cursor moves and keys', result.stderr)
            self.assertIn('37 widget events dropped', result.stderr)


if __name__ == '__main__':
    unittest.main()
