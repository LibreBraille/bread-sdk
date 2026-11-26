#include "app.c"
#include <assert.h>
#include <sys/stat.h>
#include <dirent.h>
#include <unistd.h>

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
    puts("app picker tests passed");
    return 0;
}
