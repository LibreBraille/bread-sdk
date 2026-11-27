/* picker-probe: the file picker on the reader, for emulator and device acceptance (not shipped).
 * A widget app whose root rows open each picker; everything it learns goes to standard error, one
 * "probe:" line each. "vectors" prints the firmware's own name rules and helpers next to the
 * runtime's built-in ones (docs: the file picker spec, 7.2). Run it as root with
 * /opt/bin/bread-app-run /path/picker-probe 2>/tmp/picker-probe.err; the service name is
 * com.humanware.app.pickerprobe. */
#define _GNU_SOURCE
#include "app.h"
#include <dlfcn.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

static volatile sig_atomic_t stopping;
static void stop(int signal) { (void)signal; stopping = 1; }
static const char *const editor_filter[] = {"txt", "brl", "brf", "docx", "doc", "pdf", "ban", "odt", NULL};
static char last_folder[4096], last_name[256];

/* The runtime's native handle: BreadApp's first field (a probe may look; applications may not). */
static BrtRuntime *native_of(BreadApp *app) { return *(BrtRuntime **)app; }

static void vectors(BreadApp *app) {
    static const char *const names[] = {"", " ", "...", "con", "CON.txt", "con.backup.txt", "a?b", "a/b", "a<b",
        "lpt9", "lpt10", "name.", ".hidden", "ok name.txt", "x*y", ".txt", "COM1.brf", "nul"};
    BrtRuntime *native = native_of(app);
    for (size_t i = 0; i < sizeof names / sizeof *names; i++)
        fprintf(stderr, "probe: name \"%s\" firmware %d runtime %d\n", names[i], brt_file_name_check(native, names[i]),
                bread_app_file_name(app, names[i]));
    char text[4096]; unsigned flags;
    for (size_t i = 0; i < 4; i++) {
        char label[256]; int r = bread_app_storage(app, i, text, sizeof text, label, sizeof label, &flags);
        fprintf(stderr, "probe: storage %zu -> %d %s %s %u\n", i, r, r == 1 ? text : "", r == 1 ? label : "", r == 1 ? flags : 0);
        if (r != 1) break;
    }
    int n = brt_file_devices(native, text, sizeof text);
    fprintf(stderr, "probe: devices %d %s (%s)\n", n, n >= 0 ? text : "", n < 0 ? brt_error() : "");
    fprintf(stderr, "probe: devices changed %d\n", brt_file_devices_changed(native));
    n = brt_file_date_time(native, 1577934245, text, sizeof text);
    fprintf(stderr, "probe: date 1577934245 -> %d \"%s\"\n", n, n >= 0 ? text : brt_error());
    /* TimeManager::getTimeString(t, bool, bool) with each pair of flags (a std::string returned
     * through a hidden pointer: {data, length, ...}). */
    void *(*instance)(void) = (void *(*)(void))dlsym(RTLD_DEFAULT, "_ZN11TimeManager11getInstanceEv");
    void (*clock_text)(void *, void *, long, int, int) = (void (*)(void *, void *, long, int, int))dlsym(RTLD_DEFAULT, "_ZN11TimeManager13getTimeStringB5cxx11Elbb");
    void (*date_text)(void *, void *, long, int) = (void (*)(void *, void *, long, int))dlsym(RTLD_DEFAULT, "_ZN11TimeManager13getDateStringB5cxx11Elb");
    if (instance && clock_text && date_text) {
        for (int a = 0; a < 2; a++) for (int b = 0; b < 2; b++) {
            struct { char *data; size_t length; char local[16]; } s = {0};
            clock_text(&s, instance(), 1577934245, a, b);
            fprintf(stderr, "probe: getTimeString(%d,%d) \"%.*s\"\n", a, b, (int)s.length, s.data);
        }
        for (int a = 0; a < 2; a++) {
            struct { char *data; size_t length; char local[16]; } s = {0};
            date_text(&s, instance(), 1577934245, a);
            fprintf(stderr, "probe: getDateString(%d) \"%.*s\"\n", a, (int)s.length, s.data);
        }
    }
    static const struct { const char *id; unsigned long n; } plurals[] = {{"Mess_File", 1}, {"Mess_File", 2}, {"Mess_Folder", 2},
        {"Mess_Byte", 1}, {"Mess_Byte", 105}, {"Mess_Storage", 0}, {"Mess_USB", 0}, {"Mess_GoToParent", 0}};
    for (size_t i = 0; i < sizeof plurals / sizeof *plurals; i++) {
        n = plurals[i].n ? brt_translate_plural(native, plurals[i].id, plurals[i].n, text, sizeof text)
                         : bread_app_translate(app, plurals[i].id, 0, text, sizeof text);
        fprintf(stderr, "probe: translate %s %lu -> \"%s\"\n", plurals[i].id, plurals[i].n, n >= 0 ? text : "?");
    }
    for (int braille = 0; braille < 2; braille++)
        for (size_t i = 0; i < 16; i++) {
            char id[128], name[128];
            n = brt_file_encodings(native, braille, i, id, sizeof id, name, sizeof name);
            fprintf(stderr, "probe: encoding %d %zu -> %d \"%s\" \"%s\"\n", braille, i, n, n == 1 ? id : "", n == 1 ? name : "");
            if (n != 1) break;
        }
    /* fileUtil::isIgnoredPath(const std::string &): the string passed as {data, length, ...}. */
    int (*ignored)(const void *) = (int (*)(const void *))dlsym(RTLD_DEFAULT, "_ZN8hwcommon8fileUtil13isIgnoredPathERKNSt7__cxx1112basic_stringIcSt11char_traitsIcESaIcEEE");
    static const char *const ignored_paths[] = {"/mnt/user/userdata/documents/.x/y", "/mnt/user/userdata/documents/~tmp",
        "/mnt/user/userdata/documents/a~b", "/mnt/user/userdata/documents/a.txt", ".x", "~", "a/.b/c", "/mnt/user/userdata/documents/",
        "x.", "/mnt/user/userdata/documents/ .x", "$RECYCLE.BIN", "lost+found"};
    for (size_t i = 0; ignored && i < sizeof ignored_paths / sizeof *ignored_paths; i++) {
        struct { const char *data; size_t length; char local[16]; } s = {ignored_paths[i], strlen(ignored_paths[i]), {0}};
        fprintf(stderr, "probe: ignored \"%s\" firmware %d\n", ignored_paths[i], ignored(&s) & 1);
    }
    fprintf(stderr, "probe: sort %d\n", bread_app_file_sort(app));
    static const char *const paths[] = {"/mnt/user/userdata/documents/a.txt", "/mnt/user/userdata/documents", "/mnt/usb", "/mnt/usb/sub", "/etc"};
    for (size_t i = 0; i < sizeof paths / sizeof *paths; i++) {
        bread_app_file_alias(app, paths[i], text, sizeof text);
        fprintf(stderr, "probe: alias %s -> %s\n", paths[i], text);
    }
}

static void pick(BreadApp *app, uint32_t screen, unsigned mode, unsigned flags) {
    BreadPick r = {sizeof r, mode, flags, *last_folder ? last_folder : NULL, *last_name ? last_name : NULL, NULL,
                   mode == BREAD_PICK_SAVE ? "note" : NULL, mode == BREAD_PICK_SAVE ? "txt" : NULL,
                   mode == BREAD_PICK_OPEN ? editor_filter : NULL, "UTF-8"};
    int result = bread_app_pick_file(app, screen, &r);
    fprintf(stderr, "probe: pick %u mode %u flags %u -> %d %s\n", (unsigned)screen, mode, flags, result, result < 0 ? bread_app_error() : "");
}

static void answered(BreadApp *app, const BreadEvent *e) {
    char path[4096], folder[4096], name[256], encoding[64];
    BreadPicked picked = {sizeof picked, 0, 0, 0, 0};
    int p = bread_app_picked_path(app, e->screen, path, sizeof path);
    bread_app_picked(app, e->screen, &picked);
    bread_app_picked_text(app, e->screen, BREAD_PICKED_FOLDER, folder, sizeof folder);
    bread_app_picked_text(app, e->screen, BREAD_PICKED_NAME, name, sizeof name);
    bread_app_picked_text(app, e->screen, BREAD_PICKED_ENCODING, encoding, sizeof encoding);
    fprintf(stderr, "probe: answered %u value %d path %d \"%s\" flags %u sort %u size %lld modified %lld folder \"%s\" name \"%s\" encoding \"%s\"\n",
            (unsigned)e->screen, e->value, p, p >= 0 ? path : "", picked.flags, picked.sort, (long long)picked.file_size,
            (long long)picked.modified, folder, name, encoding);
    if (e->value == 1 && e->screen == 11) { snprintf(last_folder, sizeof last_folder, "%s", folder); snprintf(last_name, sizeof last_name, "%s", name); }
}

int main(void) {
    signal(SIGTERM, stop); signal(SIGINT, stop);
    setvbuf(stderr, NULL, _IOLBF, 0);
    BreadAppOptions options = {"picker-probe", "com.humanware.app.pickerprobe", 2900, 0, BREAD_APP_WIDGETS};
    BreadApp *app = bread_app_open(&options);
    if (!app) { fprintf(stderr, "probe: open failed: %s\n", bread_app_error()); return 3; }
    BrtRow rows[] = {{1, "open"}, {2, "open folder"}, {3, "save as"}, {4, "braille open"}, {5, "vectors"}, {6, "quit"}};
    bread_app_rows(app, 0, rows, 6);
    fprintf(stderr, "probe: ready\n");
    while (!stopping) {
        BrtInput input;
        int ready = bread_app_poll(app, 50, &input);
        if (ready < 0) { fprintf(stderr, "probe: poll failed: %s\n", bread_app_error()); break; }
        if (ready == 1 && input.kind == BRT_INPUT_STATE) { BrtState s; if (!bread_app_state(app, &s)) fprintf(stderr, "probe: state focused %d current %08x\n", s.focused, (unsigned)s.current); }
        BreadEvent e;
        while (bread_app_event(app, &e) == 1) {
            if (e.kind == BREAD_EVENT_ACTIVATED && e.screen == 0) {
                if (e.row == 1) pick(app, 11, BREAD_PICK_OPEN, BREAD_PICK_MANAGE | BREAD_PICK_ENCODING);
                else if (e.row == 2) pick(app, 12, BREAD_PICK_FOLDER, 0);
                else if (e.row == 3) pick(app, 13, BREAD_PICK_SAVE, 0);
                else if (e.row == 4) pick(app, 14, BREAD_PICK_OPEN, BREAD_PICK_MANAGE | BREAD_PICK_ENCODING | BREAD_PICK_BRAILLE);
                else if (e.row == 5) vectors(app);
                else if (e.row == 6) stopping = 1;
            } else if (e.kind == BREAD_EVENT_ANSWERED && e.screen >= 11 && e.screen <= 14) answered(app, &e);
            else if (e.kind == BREAD_EVENT_FILE) {
                char from[4096], to[4096]; int k = bread_app_file_change(app, e.screen, from, sizeof from, to, sizeof to);
                fprintf(stderr, "probe: file %u kind %u -> %d \"%s\" \"%s\"\n", (unsigned)e.screen, (unsigned)e.row, k, from, to);
            } else fprintf(stderr, "probe: event %d screen %u row %u value %d\n", e.kind, (unsigned)e.screen, (unsigned)e.row, e.value);
        }
    }
    while (bread_app_close(app) == 1) { BrtInput ignored; bread_app_poll(app, 10, &ignored); }
    fprintf(stderr, "probe: closed\n");
    return 0;
}
