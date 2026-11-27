#include "app.c"
#include <assert.h>
#include <sys/stat.h>
#include <dirent.h>
#include <unistd.h>
#include <fcntl.h>
#include <time.h>

static const char *fake_error = "";
const char *brt_error(void) { return fake_error; }

/* The fake platform: the firmware's name check answers FAKE_NAME (-1: unavailable). */
static int fake_name = -1;
static int fake_name_check(void *user, const char *name) { (void)user; (void)name; return fake_name; }
static BreadPickPlatform platform;
static char root[256];

static BreadApp *fresh(void) {
    static BreadApp app;
    free(app.events);
    if (app.picker) bread_picker_free(app.picker);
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

/* Files in the temporary tree. */
static void put(const char *relative, const char *text) {
    char path[1024]; snprintf(path, sizeof path, "%s/%s", root, relative);
    FILE *f = fopen(path, "wb"); assert(f); fputs(text, f); fclose(f);
}
static char *slurp(const char *relative) {
    static char data[65536]; char path[1024]; snprintf(path, sizeof path, "%s/%s", root, relative);
    FILE *f = fopen(path, "rb"); if (!f) return NULL;
    size_t n = fread(data, 1, sizeof data - 1, f); data[n] = 0; fclose(f); return data;
}
static int entries_in(const char *relative) {
    char path[1024]; snprintf(path, sizeof path, "%s/%s", root, relative);
    DIR *d = opendir(path); assert(d); int n = 0; struct dirent *e;
    while ((e = readdir(d))) if (strcmp(e->d_name, ".") && strcmp(e->d_name, "..")) n++;
    closedir(d); return n;
}

static void sorting(void) {
    BreadApp *app = fresh();
    static char file[600]; snprintf(file, sizeof file, "%s/profile/filemanager_config.xml", root);
    char dir[600]; snprintf(dir, sizeof dir, "%s/profile", root); mkdir(dir, 0755);
    platform.sort_file = file;
    /* No file: name. Setting creates Keypad's form. */
    assert(bread_app_file_sort(app) == BREAD_SORT_NAME);
    assert(bread_app_set_file_sort(app, BREAD_SORT_SIZE) == 0);
    assert(!strcmp(slurp("profile/filemanager_config.xml"), "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n<FileManager>\n"
        "    <Path/>\n    <SortOrder>1</SortOrder>\n    <CurrentMedia>0</CurrentMedia>\n</FileManager>\n"));
    assert(bread_app_file_sort(app) == BREAD_SORT_SIZE);
    struct stat s; assert(!stat(file, &s) && (s.st_mode & 0777) == 0644);
    assert(entries_in("profile") == 1);                     /* no temporary file left behind */
    /* Keypad's own file, as it wrote it: only the digit changes. */
    static const char keypad[] = "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n<FileManager>\n    \n    \n\n    <Path/>\n"
        "    <SortOrder>0</SortOrder>\n    <CurrentMedia>0</CurrentMedia>\n</FileManager>\n";
    put("profile/filemanager_config.xml", keypad);
    assert(bread_app_file_sort(app) == BREAD_SORT_NAME);
    assert(bread_app_set_file_sort(app, BREAD_SORT_DATE) == 0 && bread_app_file_sort(app) == BREAD_SORT_DATE);
    char expected[sizeof keypad]; memcpy(expected, keypad, sizeof keypad);
    strstr(expected, "<SortOrder>")[11] = '2';
    assert(!strcmp(slurp("profile/filemanager_config.xml"), expected));
    /* Unknown content and whitespace are kept; a missing element is added before the end. */
    put("profile/filemanager_config.xml", "<?xml version=\"1.0\"?>\r\n<!-- c --><FileManager a=\"1\"><X>y</X>\r\n</FileManager>");
    assert(bread_app_file_sort(app) == BREAD_SORT_NAME);
    assert(bread_app_set_file_sort(app, BREAD_SORT_TYPE) == 0 && bread_app_file_sort(app) == BREAD_SORT_TYPE);
    assert(!strcmp(slurp("profile/filemanager_config.xml"),
        "<?xml version=\"1.0\"?>\r\n<!-- c --><FileManager a=\"1\"><X>y</X>\r\n    <SortOrder>3</SortOrder>\n</FileManager>"));
    put("profile/filemanager_config.xml", "<FileManager><SortOrder/><Path/></FileManager>");
    assert(bread_app_set_file_sort(app, BREAD_SORT_SIZE) == 0);
    assert(!strcmp(slurp("profile/filemanager_config.xml"), "<FileManager><SortOrder>1</SortOrder><Path/></FileManager>"));
    /* The first SortOrder only; whitespace around the value is read. */
    put("profile/filemanager_config.xml", "<FileManager><SortOrder> 2\n</SortOrder><SortOrder>1</SortOrder></FileManager>");
    assert(bread_app_file_sort(app) == BREAD_SORT_DATE);
    assert(bread_app_set_file_sort(app, BREAD_SORT_NAME) == 0);
    assert(!strcmp(slurp("profile/filemanager_config.xml"), "<FileManager><SortOrder>0</SortOrder><SortOrder>1</SortOrder></FileManager>"));
    /* A value out of range, or a file that is not the file manager's: name, and never overwritten. */
    put("profile/filemanager_config.xml", "<FileManager><SortOrder>7</SortOrder></FileManager>");
    assert(bread_app_file_sort(app) == BREAD_SORT_NAME);
    put("profile/filemanager_config.xml", "<Other><SortOrder>2</SortOrder></Other>");
    assert(bread_app_file_sort(app) == BREAD_SORT_NAME);
    assert(bread_app_set_file_sort(app, BREAD_SORT_SIZE) == -1 && strstr(bread_app_error(), "FileManager"));
    assert(!strcmp(slurp("profile/filemanager_config.xml"), "<Other><SortOrder>2</SortOrder></Other>"));
    put("profile/filemanager_config.xml", "<FileManagerX/>");
    assert(bread_app_set_file_sort(app, BREAD_SORT_SIZE) == -1);
    put("profile/filemanager_config.xml", "<FileManager><Path/>");
    assert(bread_app_set_file_sort(app, BREAD_SORT_SIZE) == -1 && strstr(bread_app_error(), "malformed"));
    assert(bread_app_set_file_sort(app, 4) == -1 && bread_app_set_file_sort(app, -1) == -1);
    assert(entries_in("profile") == 1);
    unlink(file);
}

/* Fake devices: Baker's getDevices XML (NULL: the call fails). */
static const char *fake_devices = "<ExternDevice></ExternDevice>";
static int fake_devices_calls;
static int fake_device_list(void *user, char *xml, size_t size) {
    (void)user; fake_devices_calls++;
    if (!fake_devices) return -1;
    size_t n = strlen(fake_devices);
    if (size) { size_t k = n < size - 1 ? n : size - 1; memcpy(xml, fake_devices, k); xml[k] = 0; }
    return (int)n;
}
static char usb_root[600], sd_root[600];
static char usb_xml[2048];

static void storage(void) {
    BreadApp *app = fresh();
    char path[700], label[300]; unsigned flags = 99;
    /* Internal storage alone. */
    fake_devices = "<ExternDevice></ExternDevice>";
    assert(bread_app_storage(app, 0, path, sizeof path, label, sizeof label, &flags) == 1);
    assert(!strcmp(path, platform.internal_root) && !strcmp(label, "Mess_Storage") && flags == 0);
    assert(bread_app_storage(app, 1, path, sizeof path, label, sizeof label, &flags) == 0);
    /* Baker's own reply with a stick: the type's message id, not the volume label; read-only. */
    assert(bread_app_storage(app, 0, NULL, 0, NULL, 0, NULL) == 1);
    fake_devices = usb_xml;
    assert(bread_app_storage(app, 1, path, sizeof path, label, sizeof label, &flags) == 1);
    assert(!strcmp(path, usb_root) && !strcmp(label, "Mess_USB") &&
           flags == (BREAD_PICKED_REMOVABLE | BREAD_PICKED_READ_ONLY));
    /* An SD card, a medium of another type (its label, entities decoded), and one not mounted. */
    static char xml[4096];
    snprintf(xml, sizeof xml, "<ExternDevice><Device id=\"mmc\" mountPoint=\"%s/\" type=\"sdcard\" label=\"X\" readOnly=\"0\"/>"
             "<Device mountPoint=\"\" type=\"usb\" label=\"gone\"/>"
             "<Device type='undefined' label='A &amp; B&apos;s' mountPoint='/mnt/other' readOnly='0'/></ExternDevice>", sd_root);
    fake_devices = xml;
    assert(bread_app_storage(app, 1, path, sizeof path, label, sizeof label, &flags) == 1);
    assert(!strcmp(path, sd_root) && !strcmp(label, "Mess_SD") && flags == BREAD_PICKED_REMOVABLE);
    assert(bread_app_storage(app, 2, path, sizeof path, label, sizeof label, &flags) == 1);
    assert(!strcmp(path, "/mnt/other") && !strcmp(label, "A & B's") && flags == BREAD_PICKED_REMOVABLE);
    assert(bread_app_storage(app, 3, path, sizeof path, label, sizeof label, &flags) == 0);
    /* Like snprintf. */
    assert(bread_app_storage(app, 2, path, 4, label, 2, NULL) == 1 && !strcmp(path, "/mn") && !strcmp(label, "A"));
    /* No answer from Baker: internal storage still, the rest an error. */
    fake_devices = NULL;
    assert(bread_app_storage(app, 0, path, sizeof path, label, sizeof label, &flags) == 1 && !strcmp(label, "Mess_Storage"));
    assert(bread_app_storage(app, 1, path, sizeof path, label, sizeof label, &flags) == -1);
    assert(bread_app_storage(app, 0, NULL, 5, NULL, 0, NULL) == -1);
    fake_devices = "<ExternDevice></ExternDevice>";
}

/* The firmware's English texts of its message ids (both catalogs), plurals as dngettext gives them;
 * any other text is unchanged, as the firmware leaves it. */
static const struct { const char *id, *one, *many; } catalog[] = {
    {"Mess_Storage", "storage", 0}, {"Mess_USB", "usb", 0}, {"Mess_SD", "sd card", 0},
    {"Mess_Cartridge", "cartridge", 0}, {"Mess_GoToParent", "go to parent", 0},
    {"Mess_SelectFolder", "select folder", 0}, {"Mess_Name", "name", 0}, {"Mess_Path", "path", 0},
    {"Mess_Type", "type", 0}, {"Mess_File", "file", "files"}, {"Mess_Folder", "folder", "folders"},
    {"Mess_Size", "size", 0}, {"Mess_Byte", "byte", "bytes"}, {"Mess_LastModDate", "modified", 0},
    {"Mess_ReadWriteStatus", "attributes", 0}, {"Mess_Readable", "readable", 0},
    {"Mess_NotReadable", "not readable", 0}, {"Mess_Writable", "writable", 0},
    {"Mess_NotWritable", "not writable", 0}, {"Mess_Close", "close", 0}, {"Mess_Deleted", "deleted", 0},
    {"Mess_Canceled", "canceled", 0}, {"Mess_MissingFolder", "missing folder", 0},
};
static int fake_translations;
static int fake_translate(void *user, const char *id, unsigned long n, char *buffer, size_t size) {
    (void)user; fake_translations++;
    const char *text = id;
    for (size_t i = 0; i < sizeof catalog / sizeof *catalog; i++)
        if (!strcmp(catalog[i].id, id)) text = n != 1 && n && catalog[i].many ? catalog[i].many : catalog[i].one;
    size_t length = strlen(text);
    if (size) { size_t k = length < size - 1 ? length : size - 1; memcpy(buffer, text, k); buffer[k] = 0; }
    return (int)length;
}
static void mkdirs(const char *relative) {
    char path[1024]; snprintf(path, sizeof path, "%s/%s", root, relative);
    for (char *s = path + strlen(root) + 1; *s; s++) if (*s == '/') { *s = 0; mkdir(path, 0755); *s = '/'; }
    mkdir(path, 0755);
}

static void aliases(void) {
    BreadApp *app = fresh();
    char path[1024], alias[1024];
    mkdirs("userdata/documents/alpha/inner");
    put("userdata/documents/a.txt", "a");
    fake_devices = usb_xml;
    mkdirs("usb/sub");
    struct { const char *relative, *expected; } cases[] = {
        {"userdata/documents/a.txt", "storage/documents/a.txt"}, {"userdata/documents", "storage/documents/"},
        {"userdata/documents/", "storage/documents/"}, {"userdata/documents/alpha/inner", "storage/documents/alpha/inner/"},
        {"userdata", "storage"}, {"usb", "usb"}, {"usb/sub", "usb/sub/"}, {"usb/gone.txt", "usb/gone.txt"},
    };
    for (size_t i = 0; i < sizeof cases / sizeof *cases; i++) {
        snprintf(path, sizeof path, "%s/%s", root, cases[i].relative);
        int length = bread_app_file_alias(app, path, alias, sizeof alias);
        if (length != (int)strlen(cases[i].expected) || strcmp(alias, cases[i].expected)) {
            fprintf(stderr, "alias %s: %s\n", cases[i].relative, alias); assert(0);
        }
    }
    /* Off every medium: as it is; like snprintf. */
    assert(bread_app_file_alias(app, "/etc/passwd", alias, sizeof alias) == 11 && !strcmp(alias, "/etc/passwd"));
    snprintf(path, sizeof path, "%s/userdata/documents/a.txt", root);
    assert(bread_app_file_alias(app, path, alias, 8) == 23 && !strcmp(alias, "storage"));
    assert(bread_app_file_alias(app, path, NULL, 0) == 23);
    assert(bread_app_file_alias(app, NULL, alias, sizeof alias) == -1);
    /* A root that is a prefix of another name is not its medium. */
    snprintf(path, sizeof path, "%s/userdatax", root);
    assert(bread_app_file_alias(app, path, alias, sizeof alias) > 0 && !strcmp(alias, path));
    fake_devices = "<ExternDevice></ExternDevice>";
}

static void reserved(void) {
    BreadApp *app = fresh();
    static const BrtRow row = {1, "a"};
    for (uint32_t id = BREAD_PICKER_FIRST_ID; ; id = BREAD_PICKER_LAST_ID) {
        assert(bread_app_push(app, id, 0) == -1 && !strcmp(bread_app_error(), "reserved screen id"));
        assert(bread_app_push_surface(app, id, 0) == -1 && !strcmp(bread_app_error(), "reserved screen id"));
        assert(bread_app_message(app, id, "m", 0, 0) == -1 && bread_app_ask(app, id, "q", "y", "n", 0) == -1);
        assert(bread_app_ask_choice(app, id, &row, 1, 0) == -1 && bread_app_document(app, id, "d") == -1);
        assert(bread_app_wait(app, id, "w", 0) == -1 && bread_app_value(app, id, "l", "", "y", "n", 0) == -1);
        assert(bread_app_form(app, id, "f", "y", "n") == -1 && bread_app_editor(app, id, "e", "") == -1);
        assert(!strcmp(bread_app_error(), "reserved screen id") && app->depth == 1);
        if (id == BREAD_PICKER_LAST_ID) break;
    }
}

/* THE FAKE NATIVE RUNTIME: containers with their kind, parent, rows (id and label as given, a
 * message id untranslated, as the firmware takes it), cursor and texts; the one current; a queue of
 * events for bread_app_poll; the focus state. Destroying refuses a container with children or an
 * unknown one, as the native runtime does. */
enum { K_LIST = 1, K_MESSAGE, K_WAIT, K_QUESTION, K_CHOICE, K_VALUE };
typedef struct {
    uint32_t id, parent; int kind, can_back, closed; size_t rows, cursor; uint32_t ids[20000]; char *labels[20000];
    char text[512]; unsigned timeout; size_t widgets;
} Fake;
static Fake *fakes[32]; static size_t fake_count; static uint32_t fake_current;
static int fake_destroy_failures, fake_focused = 1;
static Fake *fake(uint32_t id) { for (size_t i = 0; i < fake_count; i++) if (fakes[i]->id == id) return fakes[i]; return NULL; }
static void clear_rows(Fake *f) { for (size_t i = 0; i < f->rows; i++) free(f->labels[i]); f->rows = 0; f->cursor = 0; }
static int fake_create(uint32_t id, uint32_t parent, int kind, const char *text) {
    if (fake(id)) { fake_error = "duplicate container id"; return -1; }
    if (parent != BRT_NO_PARENT && parent != 0 && !fake(parent)) { fake_error = "unknown parent"; return -1; }
    assert(fake_count < 32);
    Fake *f = calloc(1, sizeof *f); assert(f);
    f->id = id; f->parent = parent; f->kind = kind; snprintf(f->text, sizeof f->text, "%s", text ? text : "");
    fakes[fake_count++] = f; return 0;
}
int brt_create_container(BrtRuntime *r, uint32_t id, uint32_t parent, const char *name) { (void)r; (void)name; return fake_create(id, parent, K_LIST, NULL); }
int brt_create_message(BrtRuntime *r, uint32_t id, uint32_t parent, const char *t, unsigned ms, int fb) {
    (void)r; (void)fb; int result = fake_create(id, parent, K_MESSAGE, t); if (!result) fake(id)->timeout = ms; return result;
}
int brt_create_wait(BrtRuntime *r, uint32_t id, uint32_t parent, const char *t, unsigned flags) {
    (void)r; (void)flags; return fake_create(id, parent, K_WAIT, t);
}
int brt_create_value(BrtRuntime *r, uint32_t id, uint32_t parent, const char *l, const char *i, const char *c,
                     const char *x, unsigned f) { (void)r; (void)l; (void)c; (void)x; (void)f; return fake_create(id, parent, K_VALUE, i); }
int brt_set_can_back(BrtRuntime *r, uint32_t id, int on) {
    (void)r; Fake *f = fake(id); if (!f) { fake_error = "unknown container id"; return -1; } f->can_back = on; return 0;
}
int brt_show_container(BrtRuntime *r, uint32_t id) {
    (void)r; if (id && !fake(id)) { fake_error = "unknown container id"; return -1; }
    fake_current = id; if (id) fake(id)->closed = 0; return 0;
}
int brt_close_container(BrtRuntime *r, uint32_t id) {
    (void)r; Fake *f = fake(id); if (!f) { fake_error = "unknown container id"; return -1; }
    if (f->parent == BRT_NO_PARENT) { fake_error = "container has no parent to return to"; return -1; }
    f->closed = 1; if (fake_current == id) fake_current = f->parent; return 0;
}
int brt_destroy_container(BrtRuntime *r, uint32_t id) {
    (void)r; Fake *f = fake(id);
    if (!f) { fake_error = "unknown container id"; ++fake_destroy_failures; return -1; }
    for (size_t j = 0; j < fake_count; j++) if (fakes[j]->parent == id) { fake_error = "container has children"; ++fake_destroy_failures; return -1; }
    for (size_t i = 0; i < fake_count; i++) if (fakes[i] == f) { fakes[i] = fakes[--fake_count]; break; }
    if (fake_current == id) fake_current = 0;
    clear_rows(f); free(f); return 0;
}
int brt_set_rows(BrtRuntime *r, uint32_t id, const BrtRow *rows, size_t count) {
    (void)r; Fake *f = fake(id); if (!f) { fake_error = "unknown container id"; return -1; }
    assert(count <= 20000);
    size_t cursor = f->cursor; clear_rows(f);
    for (size_t i = 0; i < count; i++) { f->ids[i] = rows[i].id; f->labels[i] = strdup(rows[i].label); }
    f->rows = count; f->widgets = 0; f->cursor = count ? (cursor < count ? cursor : count - 1) : 0; return 0;
}
int brt_set_cursor(BrtRuntime *r, uint32_t id, size_t index) {
    (void)r; Fake *f = fake(id); if (!f || index >= f->rows + f->widgets) { fake_error = "bad cursor"; return -1; }
    f->cursor = index; return 0;
}
int brt_state(BrtRuntime *r, BrtState *s) {
    (void)r; memset(s, 0, sizeof *s); s->focused = fake_focused; s->root_current = fake_current == 0; s->current = fake_current; return 0;
}
int brt_poll_input(BrtRuntime *r, int ms, BrtInput *in) { (void)r; (void)ms; (void)in; return 0; }
int brt_lost(BrtRuntime *r, uint64_t *lost, uint64_t *overflows) { (void)r; *lost = 0; if (overflows) *overflows = 0; return 0; }
static BrtEvent native_events[64]; static size_t native_count;
int brt_poll_event(BrtRuntime *r, int ms, BrtEvent *e) {
    (void)r; (void)ms; if (!native_count) return 0;
    *e = native_events[0]; memmove(native_events, native_events + 1, --native_count * sizeof *e); return 1;
}

/* Driving it: send one native event, poll, and collect what the app sees. */
static BreadEvent seen[64]; static size_t seen_count;
static void poll_app(BreadApp *app) {
    BrtInput input; seen_count = 0;
    assert(bread_app_poll(app, 0, &input) >= 0);
    BreadEvent e; while (bread_app_event(app, &e) == 1) { assert(seen_count < 64); seen[seen_count++] = e; }
}
static void send(BreadApp *app, enum BrtEventKind kind, uint32_t container, uint32_t row, int32_t value) {
    assert(native_count < 64);
    /* The firmware has closed a dialog to its parent before it reports it. */
    Fake *f = fake(container);
    if (f && (kind == BRT_EVENT_CLOSED || kind == BRT_EVENT_ANSWERED)) { f->closed = 1; if (fake_current == container) fake_current = f->parent; }
    native_events[native_count++] = (BrtEvent){kind, container, row, value};
    poll_app(app);
}
/* The current container's rows, "|"-joined, with the cursor's row in brackets. */
static const char *shown(uint32_t id) {
    static char out[1 << 16]; size_t k = 0; Fake *f = fake(id); if (!f) fprintf(stderr, "no container %08x (current %08x)\n", (unsigned)id, (unsigned)fake_current);
    assert(f);
    out[0] = 0;
    for (size_t i = 0; i < f->rows; i++)
        k += (size_t)snprintf(out + k, sizeof out - k, "%s%s%s%s", i ? "|" : "", i == f->cursor ? "[" : "", f->labels[i], i == f->cursor ? "]" : "");
    return out;
}
static void expect_rows(uint32_t id, const char *expected) {
    const char *got = shown(id);
    if (strcmp(got, expected)) { fprintf(stderr, "rows of %08x:\n got %s\nwant %s\n", (unsigned)id, got, expected); assert(0); }
}
/* Enter on the row labelled LABEL (after the full cell for a folder) of the current container. */
static void enter(BreadApp *app, const char *label) {
    Fake *f = fake(fake_current); assert(f);
    for (size_t i = 0; i < f->rows; i++) {
        const char *l = f->labels[i];
        if (!strcmp(l, label) || (!strncmp(l, "\xe2\xa3\xbf", 3) && !strcmp(l + 3, label))) {
            f->cursor = i; send(app, BRT_EVENT_FOCUSED, f->id, f->ids[i], (int32_t)i);
            send(app, BRT_EVENT_ACTIVATED, f->id, f->ids[i], 0); return;
        }
    }
    fprintf(stderr, "no row %s in %s\n", label, shown(fake_current)); assert(0);
}
static void back(BreadApp *app) {
    Fake *f = fake(fake_current); assert(f && f->parent == BRT_NO_PARENT && f->can_back);
    send(app, BRT_EVENT_EXIT, f->id, 0, 0);
}
static void touch(const char *relative, size_t size, time_t when) {
    char path[1024]; snprintf(path, sizeof path, "%s/%s", root, relative);
    FILE *f = fopen(path, "wb"); assert(f); for (size_t i = 0; i < size; i++) fputc('x', f); fclose(f);
    if (when) { struct timespec t[2] = {{when, 0}, {when, 0}}; assert(!utimensat(AT_FDCWD, path, t, 0)); }
}
static char documents_path[700];
#define FOLDER "\xe2\xa3\xbf"
static const char *const keypad_filter[] = {"txt", "brl", "brf", "docx", "doc", "pdf", "ban", "odt", NULL};
static BreadPick request(unsigned mode) {
    BreadPick r; memset(&r, 0, sizeof r); r.size = sizeof r; r.mode = mode; r.filter = mode == BREAD_PICK_OPEN ? keypad_filter : NULL; return r;
}
static void fixture(void) {
    static const char *folders[] = {"alpha", "alpha/inner", "Beta", "emptyfolder", "lost+found", "LOST.DIR",
        "System Volume Information", ".hiddendir", ".Trashes", "~tmpdir", "sorts", "locked"};
    char dir[1024];
    for (size_t i = 0; i < sizeof folders / sizeof *folders; i++) { snprintf(dir, sizeof dir, "userdata/documents/%s", folders[i]); mkdirs(dir); }
    mkdirs("userdata/books"); mkdirs("userdata/release-notes");
    touch("userdata/documents/a.txt", 105, 1577934245);       /* 2020-01-02 03:04:05 UTC */
    touch("userdata/documents/B.txt", 2, 1714960000);
    touch("userdata/documents/c.brf", 3000, 1650000000);
    touch("userdata/documents/d.pdf", 9, 1560000000);
    touch("userdata/documents/song.mp3", 1, 0); touch("userdata/documents/.hidden.txt", 1, 0);
    touch("userdata/documents/~lock.txt", 1, 0); touch("userdata/documents/zeta.doc", 2, 0);
    touch("userdata/documents/UPPER.TXT", 1, 0); touch("userdata/documents/noext", 1, 0);
    touch("userdata/documents/dots.tar.txt", 1, 0); touch("userdata/documents/in_alpha.txt", 1, 0);
    touch("userdata/documents/alpha/in_alpha.txt", 1, 0);
    touch("userdata/documents/this is a very long file name used to check that a row is panned rather than cut.txt", 5, 0);
    /* Sorting: the observed sizes and dates. */
    touch("userdata/documents/sorts/a.txt", 105, 1577934245); touch("userdata/documents/sorts/B.txt", 2, 1714960000);
    touch("userdata/documents/sorts/c.brf", 3000, 1650000000); touch("userdata/documents/sorts/d.pdf", 9, 1560000000);
    touch("userdata/documents/sorts/long.txt", 5, 1790000000); touch("userdata/documents/sorts/zeta.doc", 2, 1790000000);
    snprintf(documents_path, sizeof documents_path, "%s/userdata/documents", root);
}
static const char documents_rows[] = "[" FOLDER "alpha]|" FOLDER "Beta|" FOLDER "emptyfolder|" FOLDER "locked|"
    FOLDER "lost+found|" FOLDER "LOST.DIR|" FOLDER "sorts|" FOLDER "System Volume Information|a.txt|B.txt|c.brf|d.pdf|"
    "dots.tar.txt|in_alpha.txt|this is a very long file name used to check that a row is panned rather than cut.txt|"
    "UPPER.TXT|zeta.doc|Mess_GoToParent";
static char *cursor_on(const char *rows, const char *label) {
    /* ROWS with the brackets moved to LABEL. */
    static char out[1 << 14]; char plain[1 << 14]; size_t k = 0;
    for (const char *s = rows; *s; s++) if (*s != '[' && *s != ']') plain[k++] = *s;
    plain[k] = 0; k = 0;
    for (char *s = strtok(plain, "|"); s; s = strtok(NULL, "|"))
        k += (size_t)snprintf(out + k, sizeof out - k, "%s%s%s%s", k ? "|" : "", strcmp(s, label) ? "" : "[", s, strcmp(s, label) ? "" : "]");
    return out;
}
static void no_fakes_left(void) {
    if (fake_count) { fprintf(stderr, "left: %08x\n", (unsigned)fakes[0]->id); assert(0); }
    assert(fake_destroy_failures == 0);
}

static void browsing(void) {
    fixture();
    platform.sort_file = "/nonexistent/filemanager_config.xml";
    BreadApp *app = fresh();
    BreadPick r = request(BREAD_PICK_OPEN);
    /* Starts in the documents folder; the observed rows and order. */
    assert(bread_app_pick_file(app, 40, &r) == 0);
    assert(bread_app_top(app) == 40 && fake_current == 40 && fake(40)->parent == BRT_NO_PARENT && fake(40)->can_back);
    expect_rows(40, documents_rows);
    /* Into alpha and back by "go to parent" and by Exit, the cursor on the folder left. */
    enter(app, "alpha");
    expect_rows(40, "[" FOLDER "inner]|in_alpha.txt|Mess_GoToParent");
    enter(app, "inner"); expect_rows(40, "[Mess_GoToParent]");
    back(app); expect_rows(40, "[" FOLDER "inner]|in_alpha.txt|Mess_GoToParent");
    enter(app, "Mess_GoToParent"); expect_rows(40, documents_rows);
    enter(app, "Beta"); back(app); expect_rows(40, cursor_on(documents_rows, FOLDER "Beta"));
    /* Up to internal storage's root, then the storage list: no "go to parent" there. */
    back(app); expect_rows(40, FOLDER "books|[" FOLDER "documents]|" FOLDER "release-notes|Mess_GoToParent");
    enter(app, "Mess_GoToParent"); expect_rows(40, "[Mess_Storage]");
    enter(app, "Mess_Storage"); expect_rows(40, "[" FOLDER "books]|" FOLDER "documents|" FOLDER "release-notes|Mess_GoToParent");
    back(app); expect_rows(40, "[Mess_Storage]");
    /* Nothing reached the app so far. */
    assert(seen_count == 0);
    /* Exit on the storage list answers 0; the picker is popped and everything destroyed. */
    back(app);
    assert(seen_count == 1 && seen[0].kind == BREAD_EVENT_ANSWERED && seen[0].screen == 40 && seen[0].value == 0);
    assert(bread_app_top(app) == 0 && fake_current == 0);
    no_fakes_left();
    char text[1024];
    assert(bread_app_picked_path(app, 40, text, sizeof text) == 0 && !strcmp(text, ""));
    assert(bread_app_picked_text(app, 40, BREAD_PICKED_FOLDER, text, sizeof text) == 0);
    poll_app(app);
    assert(bread_app_picked_path(app, 40, text, sizeof text) == -1 && strstr(bread_app_error(), "no file picker answer"));

    /* START and SELECT; Enter on a file answers 1 with its path. */
    char alpha[800]; snprintf(alpha, sizeof alpha, "%s/alpha", documents_path);
    r.start = alpha; r.select = "in_alpha.txt";
    assert(bread_app_pick_file(app, 40, &r) == 0);
    expect_rows(40, FOLDER "inner|[in_alpha.txt]|Mess_GoToParent");
    back(app);
    enter(app, "a.txt");
    assert(seen_count == 1 && seen[0].kind == BREAD_EVENT_ANSWERED && seen[0].value == 1);
    no_fakes_left();
    char expected[1024]; snprintf(expected, sizeof expected, "%s/a.txt", documents_path);
    assert(bread_app_picked_path(app, 40, text, sizeof text) == (int)strlen(expected) && !strcmp(text, expected));
    assert(bread_app_picked_text(app, 40, BREAD_PICKED_NAME, text, sizeof text) == 5 && !strcmp(text, "a.txt"));
    assert(bread_app_picked_text(app, 40, BREAD_PICKED_FOLDER, text, sizeof text) > 0 && !strcmp(text, documents_path));
    assert(bread_app_picked_text(app, 40, 9, text, sizeof text) == -1);
    assert(bread_app_picked_text(app, 41, BREAD_PICKED_NAME, text, sizeof text) == -1);
    BreadPicked picked = {sizeof picked, 99, 99, 0, 0};
    assert(bread_app_picked(app, 40, &picked) == 0);
    assert(picked.size == sizeof picked && picked.flags == BREAD_PICKED_EXISTS && picked.sort == BREAD_SORT_NAME &&
           picked.file_size == 105 && picked.modified == 1577934245);
    picked.size = 4; assert(bread_app_picked(app, 40, &picked) == -1);
    /* A new picker may open in the same turn as the last answer; it replaces that answer. */
    r.start = "/nowhere/at/all"; r.select = "a.txt";
    assert(bread_app_pick_file(app, 41, &r) == 0);
    expect_rows(41, documents_rows);                      /* off every medium: the documents folder */
    assert(bread_app_picked_path(app, 40, text, sizeof text) == -1);
    assert(bread_app_pop(app, 41) == 0); no_fakes_left();
    snprintf(expected, sizeof expected, "%s/gone", documents_path);
    r.start = expected; assert(bread_app_pick_file(app, 41, &r) == 0); expect_rows(41, documents_rows);
    assert(bread_app_pop(app, 41) == 0);
    snprintf(expected, sizeof expected, "%s/a.txt", documents_path);
    r.start = expected; assert(bread_app_pick_file(app, 41, &r) == 0); expect_rows(41, documents_rows);
    assert(bread_app_pop(app, 41) == 0 && bread_app_top(app) == 0); no_fakes_left();
    r.start = NULL; r.select = NULL;

    /* No filter: every file but the hidden ones. */
    r.filter = NULL;
    assert(bread_app_pick_file(app, 40, &r) == 0);
    assert(strstr(shown(40), "|noext|") && strstr(shown(40), "|song.mp3|") && !strstr(shown(40), "hidden") &&
           !strstr(shown(40), "~") && !strstr(shown(40), "Trashes"));
    assert(bread_app_pop(app, 40) == 0); no_fakes_left();
    static const char *const upper[] = {"TXT", NULL};
    r.filter = upper;
    assert(bread_app_pick_file(app, 40, &r) == 0);
    assert(strstr(shown(40), "|a.txt|B.txt|dots.tar.txt|in_alpha.txt|") && !strstr(shown(40), "c.brf"));
    assert(bread_app_pop(app, 40) == 0); no_fakes_left();
    r.filter = keypad_filter;

    /* FOLDER mode: folders only, "go to parent", then "select folder", which answers the folder. */
    BreadPick f = request(BREAD_PICK_FOLDER);
    assert(bread_app_pick_file(app, 42, &f) == 0);
    expect_rows(42, "[" FOLDER "alpha]|" FOLDER "Beta|" FOLDER "emptyfolder|" FOLDER "locked|" FOLDER "lost+found|"
                FOLDER "LOST.DIR|" FOLDER "sorts|" FOLDER "System Volume Information|Mess_GoToParent|Mess_SelectFolder");
    enter(app, "alpha"); enter(app, "inner");
    expect_rows(42, "[Mess_GoToParent]|Mess_SelectFolder");
    back(app); back(app); back(app); back(app);
    expect_rows(42, "[Mess_Storage]");                    /* no "select folder" on the storage list */
    enter(app, "Mess_Storage");
    expect_rows(42, "[" FOLDER "books]|" FOLDER "documents|" FOLDER "release-notes|Mess_GoToParent|Mess_SelectFolder");
    enter(app, "Mess_SelectFolder");
    assert(seen_count == 1 && seen[0].kind == BREAD_EVENT_ANSWERED && seen[0].value == 1);
    assert(bread_app_picked_path(app, 42, text, sizeof text) > 0 && !strcmp(text, platform.internal_root));
    assert(bread_app_picked_text(app, 42, BREAD_PICKED_NAME, text, sizeof text) == 8 && !strcmp(text, "userdata"));
    assert(bread_app_picked(app, 42, &(BreadPicked){sizeof(BreadPicked), 0, 0, 0, 0}) == 0);
    no_fakes_left();
    poll_app(app);
}

static void sorted_listing(void) {
    BreadApp *app = fresh();
    char file[600]; snprintf(file, sizeof file, "%s/profile/filemanager_config.xml", root);
    platform.sort_file = file;
    char sorts[800]; snprintf(sorts, sizeof sorts, "%s/sorts", documents_path);
    BreadPick r = request(BREAD_PICK_OPEN); r.start = sorts;
    static const char *const orders[] = {
        "[a.txt]|B.txt|c.brf|d.pdf|long.txt|zeta.doc|Mess_GoToParent",
        "[B.txt]|zeta.doc|long.txt|d.pdf|a.txt|c.brf|Mess_GoToParent",
        "[d.pdf]|a.txt|c.brf|B.txt|long.txt|zeta.doc|Mess_GoToParent",
        "[c.brf]|zeta.doc|d.pdf|a.txt|B.txt|long.txt|Mess_GoToParent",
    };
    for (int order = 0; order < 4; order++) {
        assert(bread_app_set_file_sort(app, order) == 0);
        assert(bread_app_pick_file(app, 40, &r) == 0);
        expect_rows(40, orders[order]);
        /* Re-read at every listing: changed while the picker is open, the next folder follows it. */
        assert(bread_app_set_file_sort(app, (order + 1) % 4) == 0);
        back(app); enter(app, "sorts");
        expect_rows(40, orders[(order + 1) % 4]);
        enter(app, "a.txt");
        BreadPicked picked = {sizeof picked, 0, 0, 0, 0};
        assert(bread_app_picked(app, 40, &picked) == 0 && picked.sort == (unsigned)(order + 1) % 4);
        poll_app(app);
    }
    /* Folders stay first, by name, whatever the order. */
    assert(bread_app_set_file_sort(app, BREAD_SORT_SIZE) == 0);
    r.start = NULL; assert(bread_app_pick_file(app, 40, &r) == 0);
    assert(!strncmp(shown(40), "[" FOLDER "alpha]|" FOLDER "Beta|", strlen("[" FOLDER "alpha]|" FOLDER "Beta|")));
    assert(bread_app_pop(app, 40) == 0); no_fakes_left();
    unlink(file);
}

static void picker_api(void) {
    BreadApp *app = fresh();
    BreadPick r = request(BREAD_PICK_OPEN);
    /* The request's size: smaller refused; larger accepted when the unknown tail is zero. */
    struct { BreadPick pick; char tail[16]; } big; memset(&big, 0, sizeof big); big.pick = r; big.pick.size = sizeof big;
    r.size = sizeof r - 1; assert(bread_app_pick_file(app, 40, &r) == -1 && strstr(bread_app_error(), "too small"));
    r.size = sizeof r;
    big.tail[3] = 1; assert(bread_app_pick_file(app, 40, &big.pick) == -1 && strstr(bread_app_error(), "does not know"));
    big.tail[3] = 0; assert(bread_app_pick_file(app, 40, &big.pick) == 0 && bread_app_pop(app, 40) == 0);
    assert(bread_app_pick_file(app, 40, NULL) == -1);
    r.mode = 7; assert(bread_app_pick_file(app, 40, &r) == -1 && strstr(bread_app_error(), "mode")); r.mode = BREAD_PICK_OPEN;
    r.flags = 64; assert(bread_app_pick_file(app, 40, &r) == -1 && strstr(bread_app_error(), "flags")); r.flags = 0;
    r.start = "relative/path"; assert(bread_app_pick_file(app, 40, &r) == -1 && strstr(bread_app_error(), "absolute")); r.start = NULL;
    r.folder = "x"; assert(bread_app_pick_file(app, 40, &r) == -1); r.folder = NULL;
    assert(bread_app_pick_file(app, BREAD_PICKER_FIRST_ID, &r) == -1 && !strcmp(bread_app_error(), "reserved screen id"));
    assert(bread_app_pick_file(app, 0, &r) == -1 && !strcmp(bread_app_error(), "duplicate screen id"));
    no_fakes_left();
    /* One at a time; a duplicate of an open screen; room for five more screens. */
    assert(bread_app_push(app, 10, 0) == 0);
    assert(bread_app_pick_file(app, 10, &r) == -1 && !strcmp(bread_app_error(), "duplicate screen id"));
    assert(bread_app_pick_file(app, 40, &r) == 0 && fake(40)->parent == BRT_NO_PARENT);
    assert(bread_app_pick_file(app, 41, &r) == -1 && !strcmp(bread_app_error(), "a file picker is already open"));
    assert(bread_app_picked_path(app, 40, NULL, 0) == -1);   /* no answer yet */
    /* Popping the screen below closes the picker too, without an answer. */
    assert(bread_app_pop(app, 10) == 0 && bread_app_top(app) == 0 && !app->picker);
    poll_app(app); assert(seen_count == 0); no_fakes_left();
    for (uint32_t id = 100; app->depth < 27; id++) assert(bread_app_push(app, id, 0) == 0);
    assert(bread_app_pick_file(app, 40, &r) == 0 && bread_app_pop(app, 40) == 0);
    assert(bread_app_push(app, 99, 0) == 0);
    assert(bread_app_pick_file(app, 40, &r) == -1 && !strcmp(bread_app_error(), "too many screens"));
    assert(bread_app_pop(app, 100) == 0); no_fakes_left();
    /* The browser's own events never reach the app: cursor moves, Enter, Exit. */
    assert(bread_app_pick_file(app, 40, &r) == 0);
    send(app, BRT_EVENT_FOCUSED, 40, 1, 1); send(app, BRT_EVENT_KEY, 40, 1, 0xF80D); send(app, BRT_EVENT_MENU, 40, 1, 1);
    assert(seen_count == 0 && fake_current == 40);
    /* An event for a screen it no longer has is ignored. */
    send(app, BRT_EVENT_CLOSED, BREAD_PICKER_FIRST_ID + 5, 0, 0); assert(seen_count == 0);
    assert(bread_app_pop(app, 40) == 0); no_fakes_left();
}

/* A listing with a name that is not valid UTF-8 (which not every host file system can hold). */
static int odd_list(void *user, const char *dir, BreadPickEntry **out, size_t *count) {
    (void)user; (void)dir;
    *out = calloc(2, sizeof **out); assert(*out);
    (*out)[0] = (BreadPickEntry){strdup("b\xff\xc3(.txt"), 0, 1, 0, 0};
    (*out)[1] = (BreadPickEntry){strdup("\xe2\x82"), 1, 0, 0, 0};
    *count = 2; return 0;
}

static void limits(void) {
    BreadApp *app = fresh();
    BreadPick r = request(BREAD_PICK_OPEN); r.filter = NULL;
    char dir[900];
    char xpath[800]; snprintf(xpath, sizeof xpath, "%s/userdata/x", root);
    /* A name that is not valid UTF-8: U+FFFD for each bad byte in its label, its own bytes in the
     * answer. */
    mkdirs("userdata/x/odd");
    snprintf(dir, sizeof dir, "%s/odd", xpath); r.start = dir;
    platform.list = odd_list;
    assert(bread_app_pick_file(app, 40, &r) == 0);
    expect_rows(40, "[" FOLDER "\xef\xbf\xbd\xef\xbf\xbd]|b\xef\xbf\xbd\xef\xbf\xbd(.txt|Mess_GoToParent");
    send(app, BRT_EVENT_ACTIVATED, 40, 1, 0);
    char text[1024], path[1024]; snprintf(path, sizeof path, "%s/b\xff\xc3(.txt", dir);
    assert(bread_app_picked_path(app, 40, text, sizeof text) > 0 && !strcmp(text, path));
    platform.list = NULL;
    poll_app(app);
    /* A 255-byte name: one row, whole. */
    char longest[256]; memset(longest, 'n', 251); memcpy(longest + 251, ".txt", 5);
    char relative[400]; snprintf(relative, sizeof relative, "userdata/x/odd/%s", longest); touch(relative, 1, 0);
    assert(bread_app_pick_file(app, 40, &r) == 0);
    char expected[600]; snprintf(expected, sizeof expected, "[%s]|Mess_GoToParent", longest);
    expect_rows(40, expected);
    assert(bread_app_pop(app, 40) == 0);
    /* Symbolic links are followed: to a folder, a folder; to a file, a file; dangling, gone. A FIFO
     * is neither, and is dropped. */
    mkdirs("userdata/x/links");
    char target[900], link[900];
    snprintf(target, sizeof target, "%s/alpha", documents_path); snprintf(link, sizeof link, "%s/links/to-alpha", xpath); assert(!symlink(target, link));
    snprintf(target, sizeof target, "%s/a.txt", documents_path); snprintf(link, sizeof link, "%s/links/to-a.txt", xpath); assert(!symlink(target, link));
    snprintf(link, sizeof link, "%s/links/dangling.txt", xpath); assert(!symlink("/nonexistent/x", link));
    snprintf(link, sizeof link, "%s/links/fifo.txt", xpath); assert(!mkfifo(link, 0644));
    snprintf(dir, sizeof dir, "%s/links", xpath); r.start = dir;
    assert(bread_app_pick_file(app, 40, &r) == 0);
    expect_rows(40, "[" FOLDER "to-alpha]|to-a.txt|Mess_GoToParent");
    enter(app, "to-alpha"); expect_rows(40, "[" FOLDER "inner]|in_alpha.txt|Mess_GoToParent");
    assert(bread_app_pop(app, 40) == 0); no_fakes_left();
    /* An unreadable folder lists empty, as an empty one does (not as root, which reads anything). */
    if (geteuid()) {
        snprintf(dir, sizeof dir, "%s/locked", documents_path); assert(!chmod(dir, 0));
        r.start = documents_path; assert(bread_app_pick_file(app, 40, &r) == 0);
        enter(app, "locked"); expect_rows(40, "[Mess_GoToParent]");
        assert(bread_app_pop(app, 40) == 0); assert(!chmod(dir, 0755));
    }
    /* A folder gone when entered: its nearest folder that exists, and "missing folder". */
    r.filter = keypad_filter;
    mkdirs("userdata/documents/doomed/deeper");
    snprintf(dir, sizeof dir, "%s/doomed", documents_path); r.start = dir;
    assert(bread_app_pick_file(app, 40, &r) == 0);
    char deeper[1000]; snprintf(deeper, sizeof deeper, "%s/deeper", dir);
    assert(!rmdir(deeper) && !rmdir(dir));
    enter(app, "deeper");
    assert(fake_current == BREAD_PICKER_FIRST_ID + 5 && fake(fake_current)->kind == K_MESSAGE &&
           !strcmp(fake(fake_current)->text, "Mess_MissingFolder") && fake(fake_current)->timeout == 5000 &&
           fake(fake_current)->parent == 40);
    expect_rows(40, documents_rows);
    send(app, BRT_EVENT_CLOSED, BREAD_PICKER_FIRST_ID + 5, 0, 1);
    assert(seen_count == 0 && !fake(BREAD_PICKER_FIRST_ID + 5));
    /* Focus returning lists the folder again, the cursor on the same entry. */
    enter(app, "Beta"); back(app);
    fake_focused = 0; poll_app(app);
    touch("userdata/documents/Aardvark.txt", 1, 0);
    fake_focused = 1; poll_app(app);
    assert(strstr(shown(40), "[" FOLDER "Beta]") && strstr(shown(40), "|a.txt|Aardvark.txt|"));
    snprintf(path, sizeof path, "%s/Aardvark.txt", documents_path); unlink(path);
    assert(bread_app_pop(app, 40) == 0); no_fakes_left();
    /* 20 000 entries: a wait screen for one poll, then the first 16382 in order and "go to parent". */
    mkdirs("userdata/x/many");
    for (int i = 0; i < 20000; i++) {
        snprintf(path, sizeof path, "%s/many/f%05d.txt", xpath, i);
        int fd = open(path, O_CREAT | O_WRONLY, 0644); assert(fd >= 0); close(fd);
    }
    snprintf(dir, sizeof dir, "%s/many", xpath); r.start = dir;
    assert(bread_app_pick_file(app, 40, &r) == 0);
    assert(fake_current == BREAD_PICKER_FIRST_ID + 6 && fake(fake_current)->kind == K_WAIT &&
           !strcmp(fake(fake_current)->text, "Mess_Loading") && fake(40)->rows == 0);
    poll_app(app);
    assert(!fake(BREAD_PICKER_FIRST_ID + 6) && fake_current == 40 && fake(40)->rows == 16383);
    assert(!strcmp(fake(40)->labels[0], "f00000.txt") && !strcmp(fake(40)->labels[16381], "f16381.txt") &&
           !strcmp(fake(40)->labels[16382], "Mess_GoToParent"));
    assert(bread_app_pop(app, 40) == 0);
    BreadPick f = request(BREAD_PICK_FOLDER);
    for (int i = 0; i < 16400; i++) { snprintf(path, sizeof path, "%s/many/d%05d", xpath, i); assert(!mkdir(path, 0755)); }
    f.start = dir; assert(bread_app_pick_file(app, 40, &f) == 0);
    poll_app(app);
    assert(fake(40)->rows == 16384 && !strcmp(fake(40)->labels[16383], "Mess_SelectFolder"));
    assert(bread_app_pop(app, 40) == 0); no_fakes_left();
    poll_app(app);
}

/* Fake deviceDetect: 1 once after a medium came or went; -1 unwatched (the mounts file then). */
static int fake_changed;
static int fake_devices_changed(void *user) { (void)user; int c = fake_changed; if (c > 0) fake_changed = 0; return c; }

static void hotplug(void) {
    BreadApp *app = fresh();
    platform.devices_changed = fake_devices_changed;
    mkdirs("usb/sub"); touch("usb/one.txt", 1, 0); touch("usb/sub/two.txt", 1, 0);
    BreadPick r = request(BREAD_PICK_OPEN);
    fake_devices = "<ExternDevice></ExternDevice>"; fake_changed = 0;
    assert(bread_app_pick_file(app, 40, &r) == 0);
    back(app); back(app); expect_rows(40, "[Mess_Storage]");
    /* Inserted at the storage list: rebuilt, the cursor still on its medium. */
    fake_devices = usb_xml; fake_changed = 1; poll_app(app);
    expect_rows(40, "[Mess_Storage]|Mess_USB");
    send(app, BRT_EVENT_FOCUSED, 40, 0x80000001u, 1); fake(40)->cursor = 1;
    fake_changed = 1; poll_app(app); expect_rows(40, "Mess_Storage|[Mess_USB]");
    enter(app, "Mess_USB"); expect_rows(40, "[" FOLDER "sub]|one.txt|Mess_GoToParent");
    /* Inserted elsewhere: nothing changes. */
    fake_changed = 1; poll_app(app); expect_rows(40, "[" FOLDER "sub]|one.txt|Mess_GoToParent");
    enter(app, "sub"); expect_rows(40, "[two.txt]|Mess_GoToParent");
    /* Removed while inside it: the storage list, on storage, without the medium. */
    fake_devices = "<ExternDevice></ExternDevice>"; fake_changed = 1; poll_app(app);
    expect_rows(40, "[Mess_Storage]"); assert(fake_current == 40 && seen_count == 0);
    /* ...also with one of the picker's screens over the browser, which closes. */
    fake_devices = usb_xml; fake_changed = 1; poll_app(app);
    enter(app, "Mess_USB"); mkdirs("usb/gone"); enter(app, "Mess_GoToParent"); enter(app, "Mess_USB");
    char gone[700]; snprintf(gone, sizeof gone, "%s/gone", usb_root);
    expect_rows(40, "[" FOLDER "gone]|" FOLDER "sub|one.txt|Mess_GoToParent");
    assert(!rmdir(gone)); enter(app, "gone");
    assert(fake_current == BREAD_PICKER_FIRST_ID + 5);
    fake_devices = "<ExternDevice></ExternDevice>"; fake_changed = 1; poll_app(app);
    assert(fake_current == 40 && !fake(BREAD_PICKER_FIRST_ID + 5)); expect_rows(40, "[Mess_Storage]");
    /* Internal storage stays where it is when a medium goes. */
    enter(app, "Mess_Storage"); fake_changed = 1; poll_app(app);
    expect_rows(40, "[" FOLDER "books]|" FOLDER "documents|" FOLDER "release-notes|" FOLDER "x|Mess_GoToParent");
    assert(bread_app_pop(app, 40) == 0); no_fakes_left();
    /* Without the signal, the mounts file, read at most once a second. */
    static char mounts[700]; snprintf(mounts, sizeof mounts, "%s/mounts", root); platform.mounts = mounts;
    put("mounts", "/dev/root / ext4 rw 0 0\n");
    fake_changed = -1;
    assert(bread_app_pick_file(app, 40, &r) == 0);
    back(app); back(app); poll_app(app); expect_rows(40, "[Mess_Storage]");
    fake_devices = usb_xml; put("mounts", "/dev/root / ext4 rw 0 0\n/dev/sda1 /mnt/usb vfat ro 0 0\n");
    time_t until = time(NULL) + 3;
    while (fake(40)->rows < 2 && time(NULL) < until) { struct timespec t = {0, 50000000}; nanosleep(&t, NULL); poll_app(app); }
    expect_rows(40, "[Mess_Storage]|Mess_USB");
    assert(bread_app_pop(app, 40) == 0); no_fakes_left();
    fake_devices = "<ExternDevice></ExternDevice>"; fake_changed = 0; platform.mounts = NULL;
    platform.devices_changed = NULL;
}

/* Choice lists, keys and sounds. */
int brt_create_ask_choice(BrtRuntime *r, uint32_t id, uint32_t parent, const char *name, const BrtRow *rows, size_t count, size_t initial) {
    (void)r; (void)name; assert(count && initial < count);
    if (fake_create(id, parent, K_CHOICE, NULL)) return -1;
    Fake *f = fake(id);
    for (size_t i = 0; i < count; i++) { f->ids[i] = rows[i].id; f->labels[i] = strdup(rows[i].label); }
    f->rows = count; f->cursor = initial; return 0;
}
static uint32_t fake_keys[64]; static size_t fake_key_count; static unsigned fake_key_flags; static uint32_t fake_keys_of;
int brt_set_keys(BrtRuntime *r, uint32_t id, const uint32_t *codes, size_t count, unsigned flags) {
    (void)r; assert(count <= 64 && fake(id)); memcpy(fake_keys, codes, count * sizeof *codes);
    fake_key_count = count; fake_key_flags = flags; fake_keys_of = id; return 0;
}
/* The keymaps: Space+D and Ctrl+D are bound globally (baker) when FAKE_GLOBAL_DRIVE. */
static int fake_global_drive;
int brt_key_command(BrtRuntime *r, uint32_t code, const char *context, char *out, size_t size) {
    (void)r; const char *name = NULL;
    if (!strcmp(context, "baker") && (code == 0xF819 || code == 0x8020) && fake_global_drive) name = "Something";
    if (!name) return 0;
    snprintf(out, size, "%s", name); return 1;
}
static int fake_feedback[32];
int brt_feedback(BrtRuntime *r, int feedback) { (void)r; assert(feedback >= 0 && feedback < 32); fake_feedback[feedback]++; return 1; }

static const char menu_rows[] = "[Mess_CommandFileInfo]|Mess_CommandRenameFileFolder|Mess_CommandSortFileFolder|"
    "Mess_CommandWhereAmI|Mess_CommandSelectDrive|Mess_CommandDeleteFileFolder|Mess_Close";
#define MENU (BREAD_PICKER_FIRST_ID + 1)
#define DIALOG (BREAD_PICKER_FIRST_ID + 2)
#define MESSAGE (BREAD_PICKER_FIRST_ID + 5)
/* Choose the row labelled LABEL of choice list ID: its row id and index, answered. */
static void choose(BreadApp *app, uint32_t id, const char *label) {
    Fake *f = fake(id); assert(f && f->kind == K_CHOICE && fake_current == id);
    for (size_t i = 0; i < f->rows; i++) if (!strcmp(f->labels[i], label)) { send(app, BRT_EVENT_ANSWERED, id, f->ids[i], (int32_t)i); return; }
    fprintf(stderr, "no choice %s in %s\n", label, shown(id)); assert(0);
}
static void menu(BreadApp *app) {
    Fake *b = fake(40); assert(b && fake_current == 40);
    send(app, BRT_EVENT_MENU, 40, b->ids[b->cursor], (int32_t)b->cursor);
    assert(fake_current == MENU && fake(MENU)->parent == 40);
}
static void expect_message(const char *text) {
    Fake *m = fake(MESSAGE);
    if (!m || fake_current != MESSAGE || strcmp(m->text, text) || m->timeout != 5000) {
        fprintf(stderr, "message: %s (want %s)\n", m ? m->text : "none", text); assert(0);
    }
}

static void managing_menu(void) {
    BreadApp *app = fresh();
    char file[600]; snprintf(file, sizeof file, "%s/profile/filemanager_config.xml", root); platform.sort_file = file; unlink(file);
    platform.devices_changed = fake_devices_changed; fake_changed = 0;
    BreadPick r = request(BREAD_PICK_OPEN); r.flags = BREAD_PICK_MANAGE;
    /* The shortcuts: the six chords and six QWERTY keys, less those the firmware binds globally. */
    fake_global_drive = 1;
    assert(bread_app_pick_file(app, 40, &r) == 0);
    assert(fake_keys_of == 40 && fake_key_flags == 0 && fake_key_count == 12);
    for (size_t i = 0; i < fake_key_count; i++) assert(fake_keys[i] != 0xF819 && fake_keys[i] != 0x8020);
    assert(bread_app_pop(app, 40) == 0);
    fake_global_drive = 0;
    assert(bread_app_pick_file(app, 40, &r) == 0 && fake_key_count == 14);
    /* The menu: its rows in order, the cursor on info; close and Exit go back to the same row. */
    enter(app, "Beta"); back(app);
    menu(app); expect_rows(MENU, menu_rows);
    choose(app, MENU, "Mess_Close");
    assert(fake_current == 40 && !fake(MENU)); expect_rows(40, cursor_on(documents_rows, FOLDER "Beta"));
    menu(app); send(app, BRT_EVENT_CLOSED, MENU, 0, 0);
    assert(fake_current == 40 && !fake(MENU) && seen_count == 0);
    /* Info, rename and delete where there is no file or folder: the invalid-key sound. */
    int invalid = fake_feedback[8];
    enter(app, "alpha"); fake(40)->cursor = 2; send(app, BRT_EVENT_FOCUSED, 40, 0xFFFFFFF0u, 2);   /* "go to parent" */
    menu(app); choose(app, MENU, "Mess_CommandFileInfo");
    menu(app); choose(app, MENU, "Mess_CommandRenameFileFolder");
    menu(app); choose(app, MENU, "Mess_CommandDeleteFileFolder");
    assert(fake_feedback[8] == invalid + 3 && fake_current == 40);
    /* Where am i: the folder in alias form for five seconds, then the same row. */
    menu(app); choose(app, MENU, "Mess_CommandWhereAmI");
    expect_message("storage/documents/alpha/");
    send(app, BRT_EVENT_CLOSED, MESSAGE, 0, 1); assert(fake_current == 40 && !fake(MESSAGE));
    back(app); menu(app); choose(app, MENU, "Mess_CommandWhereAmI"); expect_message("storage/documents/");
    send(app, BRT_EVENT_CLOSED, MESSAGE, 0, 1);
    /* Sort: name, size, date, file type, close, the cursor on name whatever the order; a choice
     * writes the shared setting and lists the folder again, the cursor on the first row. */
    enter(app, "sorts"); enter(app, "Mess_GoToParent"); enter(app, "sorts");
    fake(40)->cursor = 3;
    menu(app); choose(app, MENU, "Mess_CommandSortFileFolder");
    expect_rows(DIALOG, "[Mess_Name]|Mess_Size|Mess_Date|Mess_FileType|Mess_Close");
    choose(app, DIALOG, "Mess_Size");
    expect_rows(40, "[B.txt]|zeta.doc|long.txt|d.pdf|a.txt|c.brf|Mess_GoToParent");
    assert(bread_app_file_sort(app) == BREAD_SORT_SIZE);
    menu(app); choose(app, MENU, "Mess_CommandSortFileFolder");
    expect_rows(DIALOG, "[Mess_Name]|Mess_Size|Mess_Date|Mess_FileType|Mess_Close");
    choose(app, DIALOG, "Mess_Close"); assert(bread_app_file_sort(app) == BREAD_SORT_SIZE && fake_current == 40);
    menu(app); choose(app, MENU, "Mess_CommandSortFileFolder"); send(app, BRT_EVENT_CLOSED, DIALOG, 0, 0);
    assert(bread_app_file_sort(app) == BREAD_SORT_SIZE && fake_current == 40);
    /* The shortcuts: a chord, the QWERTY keys (Ctrl+W where am i, Ctrl+Shift+V sort), and any other key
     * (nothing: the firmware has it). */
    send(app, BRT_EVENT_KEY, 40, 0, 0xF827); expect_rows(DIALOG, "[Mess_Name]|Mess_Size|Mess_Date|Mess_FileType|Mess_Close");
    choose(app, DIALOG, "Mess_Name"); expect_rows(40, "[a.txt]|B.txt|c.brf|d.pdf|long.txt|zeta.doc|Mess_GoToParent");
    send(app, BRT_EVENT_KEY, 40, 0, 0x8011); expect_message("storage/documents/sorts/");
    send(app, BRT_EVENT_CLOSED, MESSAGE, 0, 1);
    send(app, BRT_EVENT_KEY, 40, 0, 0xC02F); assert(fake_current == DIALOG); send(app, BRT_EVENT_CLOSED, DIALOG, 0, 0);
    invalid = fake_feedback[8]; send(app, BRT_EVENT_KEY, 40, 0, 0x4321); assert(fake_feedback[8] == invalid && fake_current == 40);
    assert(seen_count == 0);
    /* Select drive: the storage list's rows, the cursor on the current medium; a choice lists its
     * root. It follows media coming and going while it shows. */
    fake_devices = usb_xml;
    menu(app); choose(app, MENU, "Mess_CommandSelectDrive"); expect_rows(DIALOG, "[Mess_Storage]|Mess_USB");
    choose(app, DIALOG, "Mess_USB"); expect_rows(40, "[" FOLDER "sub]|one.txt|Mess_GoToParent");
    send(app, BRT_EVENT_KEY, 40, 0, 0xF819); expect_rows(DIALOG, "Mess_Storage|[Mess_USB]");
    send(app, BRT_EVENT_CLOSED, DIALOG, 0, 0);
    send(app, BRT_EVENT_KEY, 40, 0, 0xF831); expect_message("usb");
    send(app, BRT_EVENT_CLOSED, MESSAGE, 0, 1);
    back(app); send(app, BRT_EVENT_KEY, 40, 0, 0xF831); expect_message("Mess_Storage");
    send(app, BRT_EVENT_CLOSED, MESSAGE, 0, 1);
    fake_devices = "<ExternDevice></ExternDevice>"; fake_changed = 1; poll_app(app);
    send(app, BRT_EVENT_KEY, 40, 0, 0xF819); expect_rows(DIALOG, "[Mess_Storage]");
    fake_devices = usb_xml; fake_changed = 1; poll_app(app);
    expect_rows(DIALOG, "[Mess_Storage]|Mess_USB"); assert(fake_current == DIALOG);
    choose(app, DIALOG, "Mess_Storage");
    expect_rows(40, "[" FOLDER "books]|" FOLDER "documents|" FOLDER "release-notes|" FOLDER "x|Mess_GoToParent");
    assert(bread_app_pop(app, 40) == 0); no_fakes_left();
    /* Without BREAD_PICK_MANAGE: no keys taken, no menu. */
    r.flags = 0; fake_key_count = 99;
    assert(bread_app_pick_file(app, 40, &r) == 0 && fake_key_count == 99);
    send(app, BRT_EVENT_MENU, 40, 0, 0); assert(fake_current == 40 && !fake(MENU));
    assert(bread_app_pop(app, 40) == 0); no_fakes_left();
    fake_devices = "<ExternDevice></ExternDevice>"; platform.devices_changed = NULL; unlink(file);
}

/* Widgets: a status row appends; an action row is inserted at its index. */
int brt_add_status(BrtRuntime *r, uint32_t id, uint32_t row, const char *text, unsigned flags) {
    (void)r; (void)flags; Fake *f = fake(id); assert(f && f->rows < 20000);
    f->ids[f->rows] = row; f->labels[f->rows++] = strdup(text); return 0;
}
int brt_insert_row(BrtRuntime *r, uint32_t id, size_t index, uint32_t row, const char *label) {
    (void)r; Fake *f = fake(id); assert(f && index <= f->rows);
    memmove(&f->ids[index + 1], &f->ids[index], (f->rows - index) * sizeof *f->ids);
    memmove(&f->labels[index + 1], &f->labels[index], (f->rows - index) * sizeof *f->labels);
    f->ids[index] = row; f->labels[index] = strdup(label); f->rows++;
    if (f->cursor >= index && f->rows > 1 && index < f->rows - 1) f->cursor++;
    return 0;
}
static int fake_date(void *user, int64_t t, char *buffer, size_t size) {
    (void)user; return snprintf(buffer, size, "DATE(%lld)", (long long)t);
}
#define INFO (BREAD_PICKER_FIRST_ID + 4)
/* The row labelled LABEL in the current container gets the cursor, as the user moving there. */
static void focus(BreadApp *app, const char *label) {
    Fake *f = fake(fake_current); assert(f);
    for (size_t i = 0; i < f->rows; i++) {
        const char *l = f->labels[i];
        if (!strcmp(l, label) || (!strncmp(l, FOLDER, 3) && !strcmp(l + 3, label))) {
            f->cursor = i; send(app, BRT_EVENT_FOCUSED, f->id, f->ids[i], (int32_t)i); return;
        }
    }
    fprintf(stderr, "no row %s in %s\n", label, shown(fake_current)); assert(0);
}

static void information(void) {
    BreadApp *app = fresh();
    platform.date_time = fake_date;
    BreadPick r = request(BREAD_PICK_OPEN); r.flags = BREAD_PICK_MANAGE;
    assert(bread_app_pick_file(app, 40, &r) == 0);
    focus(app, "a.txt");
    menu(app); choose(app, MENU, "Mess_CommandFileInfo");
    assert(fake_current == INFO && fake(INFO)->parent == 40);
    expect_rows(INFO, "[name: a.txt]|path: storage/documents/a.txt|type: files|size: 105 bytes|"
                "modified: DATE(1577934245)|attributes: readable, writable|Mess_Close");
    /* "close" and Exit return to the same row. */
    enter(app, "Mess_Close"); assert(fake_current == 40 && !fake(INFO));
    assert(!strcmp(fake(40)->labels[fake(40)->cursor], "a.txt"));
    send(app, BRT_EVENT_KEY, 40, 0, 0xF80A); assert(fake_current == INFO);
    send(app, BRT_EVENT_CLOSED, INFO, 0, 0); assert(fake_current == 40 && !fake(INFO) && seen_count == 0);
    /* A folder: its own size and date; one byte is singular. */
    char path[900]; struct stat s; snprintf(path, sizeof path, "%s/alpha", documents_path); assert(!stat(path, &s));
    focus(app, "alpha"); send(app, BRT_EVENT_KEY, 40, 0, 0xF80A);
    char expected[1024];
    snprintf(expected, sizeof expected, "[name: alpha]|path: storage/documents/alpha/|type: folders|size: %lld bytes|"
             "modified: DATE(%lld)|attributes: readable, writable|Mess_Close", (long long)s.st_size, (long long)s.st_mtime);
    expect_rows(INFO, expected);
    send(app, BRT_EVENT_CLOSED, INFO, 0, 0);
    focus(app, "UPPER.TXT"); send(app, BRT_EVENT_KEY, 40, 0, 0xF80A);
    assert(!strcmp(fake(INFO)->labels[3], "size: 1 byte"));
    send(app, BRT_EVENT_CLOSED, INFO, 0, 0);
    /* Without the firmware's date: mm/dd/yy hh:mm:ss am|pm, local time. */
    platform.date_time = NULL;
    focus(app, "a.txt"); send(app, BRT_EVENT_KEY, 40, 0, 0x8017);
    const char *date = fake(INFO)->labels[4];
    assert(!strncmp(date, "modified: ", 10) && strlen(date) == 30 && date[12] == '/' && date[15] == '/' &&
           date[21] == ':' && date[24] == ':' && (!strcmp(date + 28, "am") || !strcmp(date + 28, "pm")));
    send(app, BRT_EVENT_CLOSED, INFO, 0, 0);
    platform.date_time = fake_date;
    /* On a read-only medium: not writable. */
    fake_devices = usb_xml;
    send(app, BRT_EVENT_KEY, 40, 0, 0xF819); choose(app, DIALOG, "Mess_USB");
    focus(app, "one.txt"); send(app, BRT_EVENT_KEY, 40, 0, 0xF80A);
    assert(!strcmp(fake(INFO)->labels[1], "path: usb/one.txt") && !strcmp(fake(INFO)->labels[5], "attributes: readable, not writable"));
    send(app, BRT_EVENT_CLOSED, INFO, 0, 0);
    /* Not on the storage list. */
    back(app); int invalid = fake_feedback[8];
    send(app, BRT_EVENT_KEY, 40, 0, 0xF80A); assert(fake_feedback[8] == invalid + 1 && fake_current == 40);
    assert(bread_app_pop(app, 40) == 0); no_fakes_left();
    fake_devices = "<ExternDevice></ExternDevice>";
}

int brt_create_question(BrtRuntime *r, uint32_t id, uint32_t parent, const char *q, const char *yes, const char *no, int fb) {
    (void)r; (void)fb;
    if (fake_create(id, parent, K_QUESTION, q)) return -1;
    Fake *f = fake(id); f->ids[0] = 0; f->labels[0] = strdup(yes); f->ids[1] = 1; f->labels[1] = strdup(no); f->rows = 2;
    return 0;
}
static const char *fake_typed = "";
int brt_value_text(BrtRuntime *r, uint32_t id, char *buffer, size_t size) {
    (void)r; Fake *f = fake(id); if (!f || f->kind != K_VALUE) { fake_error = "not a value dialog"; return -1; }
    return snprintf(buffer, size, "%s", fake_typed);
}
static int fake_rename_errno;
static int failing_rename(void *user, const char *from, const char *to) {
    (void)user; (void)from; (void)to; errno = fake_rename_errno; return -1;
}
#define QUESTION (BREAD_PICKER_FIRST_ID + 3)
/* Type TEXT in the open value dialog and confirm it (1) or cancel it (0). */
static void type(BreadApp *app, const char *text, int confirm) {
    assert(fake_current == DIALOG && fake(DIALOG)->kind == K_VALUE);
    fake_typed = text; send(app, BRT_EVENT_ANSWERED, DIALOG, 0, confirm);
}
static void expect_dialog(const char *text) {
    Fake *d = fake(DIALOG);
    if (!d || fake_current != DIALOG || d->kind != K_VALUE || strcmp(d->text, text) || d->parent != 40) {
        fprintf(stderr, "rename dialog: %s (want %s)\n", d ? d->text : "none", text); assert(0);
    }
}
static void dismiss(BreadApp *app, const char *text) { expect_message(text); send(app, BRT_EVENT_CLOSED, MESSAGE, 0, 1); }

static void renaming(void) {
    BreadApp *app = fresh();
    mkdirs("userdata/documents/ren/sub"); mkdirs("userdata/documents/ren/other");
    put("userdata/documents/ren/a.txt", "A"); put("userdata/documents/ren/B.txt", "B");
    char dir[800]; snprintf(dir, sizeof dir, "%s/ren", documents_path);
    BreadPick r = request(BREAD_PICK_OPEN); r.flags = BREAD_PICK_MANAGE; r.start = dir;
    assert(bread_app_pick_file(app, 40, &r) == 0);
    expect_rows(40, "[" FOLDER "other]|" FOLDER "sub|a.txt|B.txt|Mess_GoToParent");
    focus(app, "a.txt");
    /* F2 or the menu: the value dialog with the full name. */
    menu(app); choose(app, MENU, "Mess_CommandRenameFileFolder"); expect_dialog("a.txt");
    /* Refusals: the message, then the dialog again (empty after an empty name, else as typed). */
    type(app, "", 1); dismiss(app, "Mess_InvalidName"); expect_dialog("");
    type(app, "   ", 1); dismiss(app, "Mess_InvalidName"); expect_dialog("");
    type(app, "con", 1); dismiss(app, "Mess_InvalidName"); expect_dialog("con");
    type(app, "CON.txt", 1); dismiss(app, "Mess_InvalidName"); expect_dialog("CON.txt");
    type(app, "...", 1); dismiss(app, "Mess_InvalidName"); expect_dialog("...");
    type(app, "aB?", 1); dismiss(app, "Mess_InvalidCharacter"); expect_dialog("aB?");
    assert(slurp("userdata/documents/ren/a.txt"));
    /* A name taken: the overwrite question first; no and Exit return to the dialog. */
    type(app, "B", 1);
    assert(fake_current == QUESTION && !strcmp(fake(QUESTION)->text, "Mess_PasteOverwrite") &&
           !strcmp(shown(QUESTION), "[Mess_Yes]|Mess_No"));
    send(app, BRT_EVENT_ANSWERED, QUESTION, 0, 0); expect_dialog("B");
    type(app, "B", 1); assert(seen_count == 0);
    /* Yes replaces it: BREAD_EVENT_FILE with both paths, the list again on its first row. */
    send(app, BRT_EVENT_ANSWERED, QUESTION, 0, 1);
    assert(seen_count == 1 && seen[0].kind == BREAD_EVENT_FILE && seen[0].screen == 40 && seen[0].row == BREAD_FILE_RENAMED);
    char from[900], to[900], want_from[900], want_to[900];
    snprintf(want_from, sizeof want_from, "%s/a.txt", dir); snprintf(want_to, sizeof want_to, "%s/B.txt", dir);
    assert(bread_app_file_change(app, 40, from, sizeof from, to, sizeof to) == BREAD_FILE_RENAMED);
    assert(!strcmp(from, want_from) && !strcmp(to, want_to));
    assert(!slurp("userdata/documents/ren/a.txt") && !strcmp(slurp("userdata/documents/ren/B.txt"), "A"));
    expect_rows(40, "[" FOLDER "other]|" FOLDER "sub|B.txt|Mess_GoToParent");
    assert(fake_current == 40 && !fake(DIALOG) && !fake(QUESTION));
    poll_app(app); assert(bread_app_file_change(app, 40, from, sizeof from, to, sizeof to) == 0);
    /* No extension typed: the file keeps its own; a folder gets none. */
    focus(app, "B.txt"); send(app, BRT_EVENT_KEY, 40, 0, 0xF857); expect_dialog("B.txt");
    type(app, "c", 1); assert(seen_count == 1 && slurp("userdata/documents/ren/c.txt"));
    focus(app, "sub"); send(app, BRT_EVENT_KEY, 40, 0, 0x003C); expect_dialog("sub");
    type(app, "sub2", 1);
    assert(seen_count == 1 && bread_app_file_change(app, 40, from, sizeof from, to, sizeof to) == BREAD_FILE_RENAMED);
    snprintf(want_to, sizeof want_to, "%s/sub2", dir); assert(!strcmp(to, want_to));
    expect_rows(40, "[" FOLDER "other]|" FOLDER "sub2|c.txt|Mess_GoToParent");
    /* A folder onto a name taken, or a file onto a folder: "folder already exists". */
    focus(app, "sub2"); send(app, BRT_EVENT_KEY, 40, 0, 0x200F857); type(app, "other", 1);
    dismiss(app, "Mess_FileFolderNameAlreadyExists"); expect_dialog("other");
    type(app, "x", 0); assert(fake_current == 40 && seen_count == 0);              /* cancel */
    mkdirs("userdata/documents/ren/f.txt");
    focus(app, "c.txt"); send(app, BRT_EVENT_KEY, 40, 0, 0xF857); type(app, "f", 1);
    dismiss(app, "Mess_FileFolderNameAlreadyExists"); expect_dialog("f"); send(app, BRT_EVENT_ANSWERED, DIALOG, 0, 0);
    snprintf(want_to, sizeof want_to, "%s/f.txt", dir); assert(!rmdir(want_to));
    /* The same name: nothing to do. A change of case only. */
    focus(app, "c.txt"); send(app, BRT_EVENT_KEY, 40, 0, 0xF857); type(app, "c.txt", 1);
    assert(fake_current == 40 && seen_count == 0);
    focus(app, "c.txt"); send(app, BRT_EVENT_KEY, 40, 0, 0xF857); type(app, "C.txt", 1);
    assert(seen_count == 1 && bread_app_file_change(app, 40, from, sizeof from, to, sizeof to) == BREAD_FILE_RENAMED);
    snprintf(want_to, sizeof want_to, "%s/C.txt", dir); assert(!strcmp(to, want_to) && slurp("userdata/documents/ren/C.txt"));
    expect_rows(40, "[" FOLDER "other]|" FOLDER "sub2|C.txt|Mess_GoToParent");
    assert(entries_in("userdata/documents/ren") == 3);
    /* The rename failing: "write protected" for EROFS, else "error"; the list keeps its cursor. */
    platform.rename = failing_rename;
    fake_rename_errno = EROFS; focus(app, "C.txt");
    send(app, BRT_EVENT_KEY, 40, 0, 0xF857); type(app, "d", 1); dismiss(app, "Mess_ReadOnly");
    fake_rename_errno = EIO;
    send(app, BRT_EVENT_KEY, 40, 0, 0xF857); type(app, "d", 1); dismiss(app, "Mess_Error");
    assert(!strcmp(fake(40)->labels[fake(40)->cursor], "C.txt") && seen_count == 0);
    platform.rename = NULL;
    /* On a read-only medium: "write protected", no dialog. */
    fake_devices = usb_xml;
    send(app, BRT_EVENT_KEY, 40, 0, 0x8020); choose(app, DIALOG, "Mess_USB");
    focus(app, "one.txt"); send(app, BRT_EVENT_KEY, 40, 0, 0xF857); dismiss(app, "Mess_ReadOnly");
    assert(fake_current == 40 && !fake(DIALOG));
    assert(bread_app_pop(app, 40) == 0); no_fakes_left();
    fake_devices = "<ExternDevice></ExternDevice>";
}

static char fake_said[256];
int brt_say(BrtRuntime *r, const char *text) { (void)r; snprintf(fake_said, sizeof fake_said, "%s", text); return 1; }
static int failing_remove(void *user, const char *path, int recursive) { (void)user; (void)path; (void)recursive; errno = fake_rename_errno; return -1; }

static void deleting(void) {
    BreadApp *app = fresh();
    mkdirs("userdata/documents/del/full/deeper"); put("userdata/documents/del/full/deeper/x.txt", "x");
    put("userdata/documents/del/full/y.txt", "y"); put("userdata/documents/del/a.txt", "a"); put("userdata/documents/del/b.txt", "b");
    char dir[800]; snprintf(dir, sizeof dir, "%s/del", documents_path);
    BreadPick r = request(BREAD_PICK_OPEN); r.flags = BREAD_PICK_MANAGE; r.start = dir;
    assert(bread_app_pick_file(app, 40, &r) == 0);
    /* The question, the cursor on it; cancel and Exit: the list again on its first row, "canceled". */
    focus(app, "b.txt");
    menu(app); choose(app, MENU, "Mess_CommandDeleteFileFolder");
    assert(fake_current == QUESTION && !strcmp(fake(QUESTION)->text, "Mess_ConfirmDeletionQuestion") &&
           !strcmp(shown(QUESTION), "[Mess_Confirm]|Mess_Cancel") && fake(QUESTION)->parent == 40);
    send(app, BRT_EVENT_ANSWERED, QUESTION, 0, 0);
    dismiss(app, "Mess_Canceled"); expect_rows(40, "[" FOLDER "full]|a.txt|b.txt|Mess_GoToParent");
    assert(seen_count == 0 && slurp("userdata/documents/del/b.txt"));
    /* Ok: deleted, BREAD_EVENT_FILE, "deleted" spoken, the first row. */
    focus(app, "b.txt"); send(app, BRT_EVENT_KEY, 40, 0, 0x200F876); assert(fake_current == QUESTION);
    send(app, BRT_EVENT_ANSWERED, QUESTION, 0, 1);
    assert(seen_count == 1 && seen[0].kind == BREAD_EVENT_FILE && seen[0].row == BREAD_FILE_DELETED);
    char from[900], to[900], want[900]; snprintf(want, sizeof want, "%s/b.txt", dir);
    assert(bread_app_file_change(app, 40, from, sizeof from, to, sizeof to) == BREAD_FILE_DELETED && !strcmp(from, want) && !*to);
    assert(!slurp("userdata/documents/del/b.txt") && !strcmp(fake_said, "deleted") && fake_current == 40);
    expect_rows(40, "[" FOLDER "full]|a.txt|Mess_GoToParent");
    /* A folder, with everything in it. */
    focus(app, "full"); send(app, BRT_EVENT_KEY, 40, 0, 0x006F); send(app, BRT_EVENT_ANSWERED, QUESTION, 0, 1);
    assert(seen_count == 1 && entries_in("userdata/documents/del") == 1);
    expect_rows(40, "[a.txt]|Mess_GoToParent");
    /* Failing: "write protected" for EROFS, else "error". */
    platform.remove = failing_remove;
    fake_rename_errno = EROFS; send(app, BRT_EVENT_KEY, 40, 0, 0xF876); send(app, BRT_EVENT_ANSWERED, QUESTION, 0, 1);
    dismiss(app, "Mess_ReadOnly");
    fake_rename_errno = EACCES; send(app, BRT_EVENT_KEY, 40, 0, 0xF876); send(app, BRT_EVENT_ANSWERED, QUESTION, 0, 1);
    dismiss(app, "Mess_Error"); assert(seen_count == 0 && slurp("userdata/documents/del/a.txt"));
    platform.remove = NULL;
    /* Not on "go to parent"; not on a read-only medium (no question). */
    int invalid = fake_feedback[8];
    focus(app, "Mess_GoToParent"); send(app, BRT_EVENT_KEY, 40, 0, 0xF876); assert(fake_feedback[8] == invalid + 1);
    fake_devices = usb_xml;
    send(app, BRT_EVENT_KEY, 40, 0, 0xF819); choose(app, DIALOG, "Mess_USB");
    focus(app, "one.txt"); send(app, BRT_EVENT_KEY, 40, 0, 0xF876); dismiss(app, "Mess_ReadOnly");
    assert(fake_current == 40 && !fake(QUESTION));
    assert(bread_app_pop(app, 40) == 0); no_fakes_left();
    fake_devices = "<ExternDevice></ExternDevice>";
}

/* The firmware's encodings: one text encoding, and three braille ones (the current one is "UTF-8"). */
static int fake_encodings(void *user, int braille, size_t index, char *id, size_t id_size, char *name, size_t name_size) {
    (void)user;
    static const char *const text[][2] = {{"Mess_Text1", "T1"}}, *const brf[][2] = {{"Mess_Braille1", "b1"}, {"Mess_Braille2", "b2"}, {"Mess_Braille3", "UTF-8"}};
    if (index >= (braille ? 3u : 1u)) return 0;
    snprintf(id, id_size, "%s", braille ? brf[index][0] : text[index][0]); snprintf(name, name_size, "%s", braille ? brf[index][1] : text[index][1]);
    return 1;
}
static void encodings(void) {
    BreadApp *app = fresh();
    BreadPick r = request(BREAD_PICK_OPEN); r.flags = BREAD_PICK_MANAGE | BREAD_PICK_ENCODING; r.encoding = "UTF-8";
    assert(bread_app_pick_file(app, 40, &r) == 0);
    menu(app);
    expect_rows(MENU, "[Mess_CommandFileInfo]|Mess_CommandRenameFileFolder|Mess_CommandSortFileFolder|"
        "Mess_CommandWhereAmI|Mess_CommandSelectDrive|Mess_CommandDeleteFileFolder|Mess_SelectEncoding|Mess_Close");
    choose(app, MENU, "Mess_SelectEncoding");
    expect_rows(DIALOG, "Mess_UTF-16|[Mess_UTF-8]|Mess_Windows-1252|Mess_Close");
    choose(app, DIALOG, "Mess_Windows-1252"); assert(fake_current == 40);
    /* The menu again: the cursor on the one chosen; close and Exit leave it. */
    menu(app); choose(app, MENU, "Mess_SelectEncoding"); expect_rows(DIALOG, "Mess_UTF-16|Mess_UTF-8|[Mess_Windows-1252]|Mess_Close");
    choose(app, DIALOG, "Mess_Close");
    menu(app); choose(app, MENU, "Mess_SelectEncoding"); send(app, BRT_EVENT_CLOSED, DIALOG, 0, 0); assert(fake_current == 40);
    /* Reported even when cancelled. */
    back(app); back(app); back(app);
    assert(seen_count == 1 && seen[0].kind == BREAD_EVENT_ANSWERED && seen[0].value == 0);
    char text[64];
    assert(bread_app_picked_text(app, 40, BREAD_PICKED_ENCODING, text, sizeof text) == 12 && !strcmp(text, "Windows-1252"));
    poll_app(app);
    /* Not chosen: the request's. The braille editor's list. Without the flag, no row. */
    assert(bread_app_pick_file(app, 40, &r) == 0); enter(app, "a.txt");
    assert(bread_app_picked_text(app, 40, BREAD_PICKED_ENCODING, text, sizeof text) == 5 && !strcmp(text, "UTF-8"));
    poll_app(app);
    r.flags |= BREAD_PICK_BRAILLE; r.encoding = "utf-8";
    assert(bread_app_pick_file(app, 40, &r) == 0);
    menu(app); choose(app, MENU, "Mess_SelectEncoding"); expect_rows(DIALOG, "Mess_ISO-8859-15|[Mess_DefaultBrfEncoding]|Mess_Close");
    choose(app, DIALOG, "Mess_ISO-8859-15"); enter(app, "a.txt");
    assert(bread_app_picked_text(app, 40, BREAD_PICKED_ENCODING, text, sizeof text) == 11 && !strcmp(text, "ISO-8859-15"));
    poll_app(app);
    /* The firmware's own lists where it has them (Encodings::getEncodingsMap, getBrfEncodingsMap). */
    platform.encodings = fake_encodings;
    assert(bread_app_pick_file(app, 40, &r) == 0);
    menu(app); choose(app, MENU, "Mess_SelectEncoding"); expect_rows(DIALOG, "Mess_Braille1|Mess_Braille2|[Mess_Braille3]|Mess_Close");
    choose(app, DIALOG, "Mess_Braille2"); enter(app, "a.txt");
    assert(bread_app_picked_text(app, 40, BREAD_PICKED_ENCODING, text, sizeof text) == 2 && !strcmp(text, "b2"));
    poll_app(app);
    r.flags &= ~(unsigned)BREAD_PICK_BRAILLE; r.encoding = "T1";
    assert(bread_app_pick_file(app, 40, &r) == 0);
    menu(app); choose(app, MENU, "Mess_SelectEncoding"); expect_rows(DIALOG, "[Mess_Text1]|Mess_Close");
    choose(app, DIALOG, "Mess_Close"); enter(app, "a.txt");
    assert(bread_app_picked_text(app, 40, BREAD_PICKED_ENCODING, text, sizeof text) == 2 && !strcmp(text, "T1"));
    poll_app(app);
    platform.encodings = NULL;
    r.flags = BREAD_PICK_MANAGE; r.encoding = NULL;
    assert(bread_app_pick_file(app, 40, &r) == 0); menu(app); expect_rows(MENU, menu_rows); choose(app, MENU, "Mess_Close");
    enter(app, "a.txt");
    assert(bread_app_picked_text(app, 40, BREAD_PICKED_ENCODING, text, sizeof text) == 0 && !*text);
    poll_app(app); no_fakes_left();
}

/* Text fields: a row labelled "LABEL=VALUE"; VALUE is the last committed text. EDITING is the field
 * brt_edit_field put into edit mode (0 none). */
static struct { uint32_t container, id; char value[512], label[64]; } fields[8]; static size_t field_count;
static uint32_t fake_editing;
static void field_row(Fake *f, size_t k) {
    for (size_t i = 0; i < f->rows; i++) if (f->ids[i] == fields[k].id && !strncmp(f->labels[i], fields[k].label, strlen(fields[k].label))) {
        free(f->labels[i]); char row[600]; snprintf(row, sizeof row, "%s=%s", fields[k].label, fields[k].value); f->labels[i] = strdup(row);
    }
}
int brt_add_text(BrtRuntime *r, uint32_t id, uint32_t field, const char *label, const char *initial, unsigned flags) {
    (void)r; (void)flags; Fake *f = fake(id); assert(f && field_count < 8);
    fields[field_count].container = id; fields[field_count].id = field;
    snprintf(fields[field_count].value, sizeof fields[field_count].value, "%s", initial);
    snprintf(fields[field_count].label, sizeof fields[field_count].label, "%s", label);
    f->ids[f->rows] = field; f->labels[f->rows++] = strdup(label); field_row(f, field_count++); return 0;
}
static int field_of(uint32_t id, uint32_t field) {
    for (size_t i = 0; i < field_count; i++) if (fields[i].container == id && fields[i].id == field) return (int)i;
    return -1;
}
int brt_text_value(BrtRuntime *r, uint32_t id, uint32_t field, char *buffer, size_t size) {
    (void)r; int k = field_of(id, field); if (k < 0) { fake_error = "unknown text field id"; return -1; }
    return snprintf(buffer, size, "%s", fields[k].value);
}
int brt_set_text(BrtRuntime *r, uint32_t id, uint32_t field, const char *value) {
    (void)r; int k = field_of(id, field); if (k < 0) return -1;
    snprintf(fields[k].value, sizeof fields[k].value, "%s", value); field_row(fake(id), (size_t)k); return 0;
}
int brt_set_label(BrtRuntime *r, uint32_t id, size_t row, const char *text) {
    (void)r; Fake *f = fake(id); if (!f || row >= f->rows) return -1;
    free(f->labels[row]); f->labels[row] = strdup(text); return 0;
}
int brt_edit_field(BrtRuntime *r, uint32_t id, uint32_t field) {
    (void)r; int k = field_of(id, field); if (k < 0) return -1;
    fake_editing = field; Fake *f = fake(id);
    for (size_t i = 0; i < f->rows; i++) if (f->ids[i] == field) f->cursor = i;
    return 0;
}
/* The user types TEXT in the form's field and presses Enter: the field commits and reports. */
static void commit_name(BreadApp *app, uint32_t id, const char *text) {
    assert(fake_current == id && fake_editing == 1);
    int k = field_of(id, 1); assert(k >= 0);
    snprintf(fields[k].value, sizeof fields[k].value, "%s", text); field_row(fake(id), (size_t)k);
    fake_editing = 0; send(app, BRT_EVENT_ACTIVATED, id, 1, 0);
}
static void refused(BreadApp *app, const char *text, const char *value) {
    expect_message(text); assert(fake(MESSAGE)->parent == 40);
    fake_editing = 0; send(app, BRT_EVENT_CLOSED, MESSAGE, 0, 1);
    assert(fake_current == 40 && fake_editing == 1 && !strcmp(fields[field_of(40, 1)].value, value));
}
#define CHOOSER BREAD_PICKER_FIRST_ID

static void saving(void) {
    BreadApp *app = fresh(); field_count = 0;
    char alpha[800], expected[1024], text[1024]; snprintf(alpha, sizeof alpha, "%s/alpha", documents_path);
    BreadPick s = request(BREAD_PICK_SAVE); s.filter = NULL;
    /* The extension is required, without '/' or '.'. */
    assert(bread_app_pick_file(app, 40, &s) == -1 && strstr(bread_app_error(), "extension"));
    s.extension = ""; assert(bread_app_pick_file(app, 40, &s) == -1);
    s.extension = "t.x"; assert(bread_app_pick_file(app, 40, &s) == -1);
    s.extension = "a/b"; assert(bread_app_pick_file(app, 40, &s) == -1);
    no_fakes_left();
    s.extension = "txt";
    /* The destination is FOLDER, else the documents folder, wherever an OPEN picker was left. */
    BreadPick o = request(BREAD_PICK_OPEN); o.start = alpha;
    assert(bread_app_pick_file(app, 41, &o) == 0); enter(app, "in_alpha.txt"); poll_app(app);
    s.name = "note";
    assert(bread_app_pick_file(app, 40, &s) == 0);
    expect_rows(40, "[Mess_Filename=note]|Mess_Save|Mess_Cancel|Mess_ChangePath|storage/documents/");
    assert(bread_app_pop(app, 40) == 0); poll_app(app);
    s.folder = alpha;
    assert(bread_app_pick_file(app, 40, &s) == 0);
    assert(fake(40)->parent == BRT_NO_PARENT && fake(40)->can_back && fake_current == 40 && fake_editing == 1);
    expect_rows(40, "[Mess_Filename=note]|Mess_Save|Mess_Cancel|Mess_ChangePath|storage/documents/alpha/");
    /* Refusals, each back to the field, editing. */
    commit_name(app, 40, ""); refused(app, "Mess_FileNameCannotBeEmpty", "");
    commit_name(app, 40, "   "); refused(app, "Mess_FileNameCannotBeEmpty", "");
    commit_name(app, 40, "x*y"); refused(app, "Mess_InvalidCharacter", "x*y");
    commit_name(app, 40, "con"); refused(app, "Mess_InvalidName", "con");
    mkdirs("userdata/documents/alpha/dirx.txt");
    commit_name(app, 40, "dirx"); refused(app, "Mess_FileFolderNameAlreadyExists", "dirx");
    snprintf(expected, sizeof expected, "%s/dirx.txt", alpha); assert(!rmdir(expected));
    /* An existing file: the overwrite question, yes then no; no and Exit go back to the field. */
    commit_name(app, 40, "in_alpha");
    assert(fake_current == QUESTION && !strcmp(fake(QUESTION)->text, "Mess_PasteOverwrite") &&
           !strcmp(shown(QUESTION), "[Mess_Yes]|Mess_No") && fake(QUESTION)->parent == 40);
    fake_editing = 0; send(app, BRT_EVENT_ANSWERED, QUESTION, 0, 0); assert(fake_current == 40 && fake_editing == 1);
    commit_name(app, 40, "in_alpha"); send(app, BRT_EVENT_ANSWERED, QUESTION, 0, 1);
    assert(seen_count == 1 && seen[0].kind == BREAD_EVENT_ANSWERED && seen[0].screen == 40 && seen[0].value == 1);
    snprintf(expected, sizeof expected, "%s/in_alpha.txt", alpha);
    assert(bread_app_picked_path(app, 40, text, sizeof text) > 0 && !strcmp(text, expected));
    BreadPicked picked = {sizeof picked, 0, 0, 0, 0};
    assert(bread_app_picked(app, 40, &picked) == 0 && picked.flags == (BREAD_PICKED_EXISTS | BREAD_PICKED_OVERWRITE));
    assert(bread_app_picked_text(app, 40, BREAD_PICKED_NAME, text, sizeof text) > 0 && !strcmp(text, "in_alpha.txt"));
    assert(bread_app_picked_text(app, 40, BREAD_PICKED_FOLDER, text, sizeof text) > 0 && !strcmp(text, alpha));
    no_fakes_left(); poll_app(app); field_count = 0;
    /* A new name; one that already ends with the extension, in any case, keeps it. */
    s.folder = documents_path; s.name = NULL;
    assert(bread_app_pick_file(app, 40, &s) == 0);
    expect_rows(40, "[Mess_Filename=]|Mess_Save|Mess_Cancel|Mess_ChangePath|storage/documents/");
    commit_name(app, 40, "Fresh.TXT");
    snprintf(expected, sizeof expected, "%s/Fresh.TXT", documents_path);
    assert(seen_count == 1 && bread_app_picked_path(app, 40, text, sizeof text) > 0 && !strcmp(text, expected));
    assert(bread_app_picked(app, 40, &picked) == 0 && picked.flags == 0);
    poll_app(app); field_count = 0;
    /* "save" checks as Enter does; "cancel" and Exit answer 0. */
    assert(bread_app_pick_file(app, 40, &s) == 0);
    int k = field_of(40, 1); snprintf(fields[k].value, sizeof fields[k].value, "via save");
    focus(app, "Mess_Save"); send(app, BRT_EVENT_ACTIVATED, 40, 2, 0);
    snprintf(expected, sizeof expected, "%s/via save.txt", documents_path);
    assert(seen_count == 1 && bread_app_picked_path(app, 40, text, sizeof text) > 0 && !strcmp(text, expected));
    poll_app(app); field_count = 0;
    assert(bread_app_pick_file(app, 40, &s) == 0); enter(app, "Mess_Cancel");
    assert(seen_count == 1 && seen[0].value == 0); poll_app(app); field_count = 0;
    assert(bread_app_pick_file(app, 40, &s) == 0); send(app, BRT_EVENT_EXIT, 40, 0, 0);
    assert(seen_count == 1 && seen[0].value == 0 && bread_app_picked_path(app, 40, text, sizeof text) == 0); poll_app(app); field_count = 0;
    /* "change path": a folder browser at START; "select folder" relabels the folder row and edits
     * the field again; Exit on its storage list returns unchanged. */
    s.start = alpha;
    assert(bread_app_pick_file(app, 40, &s) == 0);
    enter(app, "Mess_ChangePath");
    assert(fake_current == CHOOSER && fake(CHOOSER)->parent == BRT_NO_PARENT && fake(CHOOSER)->can_back);
    expect_rows(CHOOSER, "[" FOLDER "inner]|Mess_GoToParent|Mess_SelectFolder");
    back(app); enter(app, "Beta"); enter(app, "Mess_SelectFolder");
    assert(fake_current == 40 && !fake(CHOOSER) && fake_editing == 1);
    expect_rows(40, "[Mess_Filename=]|Mess_Save|Mess_Cancel|Mess_ChangePath|storage/documents/Beta/");
    focus(app, "storage/documents/Beta/"); send(app, BRT_EVENT_ACTIVATED, 40, 5, 0);   /* the folder row: change path */
    assert(fake_current == CHOOSER);
    back(app); back(app); back(app); expect_rows(CHOOSER, "[Mess_Storage]");
    back(app); assert(fake_current == 40 && !fake(CHOOSER));
    assert(!strcmp(fake(40)->labels[4], "storage/documents/Beta/") && seen_count == 0);
    commit_name(app, 40, "b");
    snprintf(expected, sizeof expected, "%s/Beta/b.txt", documents_path);
    assert(seen_count == 1 && bread_app_picked_path(app, 40, text, sizeof text) > 0 && !strcmp(text, expected));
    poll_app(app); field_count = 0; no_fakes_left();
    /* A read-only destination; one gone; one on a medium removed while the form shows. */
    fake_devices = usb_xml; platform.devices_changed = fake_devices_changed; fake_changed = 0;
    assert(bread_app_pick_file(app, 40, &s) == 0);
    enter(app, "Mess_ChangePath"); back(app); back(app); back(app);
    expect_rows(CHOOSER, "[Mess_Storage]|Mess_USB"); enter(app, "Mess_USB"); enter(app, "Mess_SelectFolder");
    assert(!strcmp(fake(40)->labels[4], "usb"));
    commit_name(app, 40, "q"); refused(app, "Mess_ReadOnly", "q");
    fake_devices = "<ExternDevice></ExternDevice>"; fake_changed = 1; poll_app(app);
    assert(!strcmp(fake(40)->labels[4], "storage/documents/")); expect_message("Mess_MissingFolder");
    fake_editing = 0; send(app, BRT_EVENT_CLOSED, MESSAGE, 0, 1); assert(fake_editing == 1);
    enter(app, "Mess_ChangePath"); back(app); enter(app, "emptyfolder"); enter(app, "Mess_SelectFolder");
    char empty[900]; snprintf(empty, sizeof empty, "%s/emptyfolder", documents_path); assert(!rmdir(empty));
    commit_name(app, 40, "q"); refused(app, "Mess_MissingFolder", "q");
    assert(!mkdir(empty, 0755));
    /* The chooser follows hotplug as the browser does. */
    enter(app, "Mess_ChangePath"); back(app); back(app); back(app); expect_rows(CHOOSER, "[Mess_Storage]");
    fake_devices = usb_xml; fake_changed = 1; poll_app(app); expect_rows(CHOOSER, "[Mess_Storage]|Mess_USB");
    assert(bread_app_pop(app, 40) == 0 && seen_count == 0); no_fakes_left();
    fake_devices = "<ExternDevice></ExternDevice>"; platform.devices_changed = NULL; field_count = 0;
}

int main(int argc, char **argv) {
    assert(argc == 2);
    snprintf(root, sizeof root, "%s", argv[1]);
    platform.name_check = fake_name_check;
    platform.devices = fake_device_list;
    platform.translate = fake_translate;
    static char internal[600], documents[700];
    snprintf(internal, sizeof internal, "%s/userdata", root); mkdir(internal, 0755);
    snprintf(documents, sizeof documents, "%s/documents", internal); mkdir(documents, 0755);
    platform.internal_root = internal; platform.documents = documents;
    snprintf(usb_root, sizeof usb_root, "%s/usb", root); mkdir(usb_root, 0755);
    snprintf(sd_root, sizeof sd_root, "%s/sd", root); mkdir(sd_root, 0755);
    snprintf(usb_xml, sizeof usb_xml, "<ExternDevice><Device id=\"sda1\" path=\"/dev/sda1\" mountPoint=\"%s\" type=\"usb\" "
             "label=\"BREADEMU\" productId=\"0001\" vendorId=\"46f4\" readOnly=\"1\" readOnlyType=\"0\"/></ExternDevice>", usb_root);
    bread_picker_test_platform = &platform;
    names();
    sorting();
    storage();
    aliases();
    reserved();
    browsing();
    sorted_listing();
    picker_api();
    limits();
    hotplug();
    managing_menu();
    information();
    renaming();
    deleting();
    encodings();
    saving();
    puts("app picker tests passed");
    return 0;
}
