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

int main(int argc, char **argv) {
    assert(argc == 2);
    snprintf(root, sizeof root, "%s", argv[1]);
    platform.name_check = fake_name_check;
    bread_picker_test_platform = &platform;
    names();
    sorting();
    puts("app picker tests passed");
    return 0;
}
