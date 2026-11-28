/* Host test of device.c (bread_app_device, bread_app_encodings) over a fake firmware: a model name,
 * a system language, its own encodings lists and a message catalog that knows some of the
 * encodings' ids. ARGV[1] is a scratch directory for sw-versions files. */
#include "device.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static char last[256];
void bread_runtime_error(const char *text) { snprintf(last, sizeof last, "%s", text); }
static int failures;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%s:%d: %s (%s)\n", __FILE__, __LINE__, #c, last); failures++; } } while (0)

static const char *model = "_HWBT20", *language = "en_US";
static int copy(const char *text, char *buffer, size_t size) {
    if (!text) return -1;
    if (size) snprintf(buffer, size, "%s", text);
    return (int)strlen(text);
}
int brt_model_name(BrtRuntime *n, char *b, size_t s) { (void)n; return copy(model, b, s); }
int brt_system_language(BrtRuntime *n, char *b, size_t s) { (void)n; return copy(language, b, s); }
int brt_translate(BrtRuntime *n, const char *id, int speech, char *b, size_t s) {
    (void)n; (void)speech;
    if (!strcmp(id, "Mess_UTF-8")) return copy("utf 8", b, s);
    if (!strcmp(id, "Mess_DefaultBrfEncoding")) return copy("default BRF encoding", b, s);
    return copy(id, b, s);
}
/* The firmware's own lists (Encodings::getEncodingsMap, getBrfEncodingsMap), key order: each entry
 * the encoding's name and its message id. Unavailable (-1) unless set; -1 from entry FAIL_AT on. */
typedef struct { const char *name, *id; } Entry;
static const Entry *firmware[2];
static size_t firmware_count[2], fail_at = (size_t)-1;
int brt_file_encodings(BrtRuntime *n, int braille, size_t index, char *id, size_t id_size, char *name, size_t name_size) {
    (void)n;
    braille = braille != 0;
    if (!firmware[braille] || index >= fail_at) return -1;
    if (index >= firmware_count[braille]) return 0;
    copy(firmware[braille][index].id, id, id_size);
    copy(firmware[braille][index].name, name, name_size);
    return 1;
}
static void set_firmware(int braille, const Entry *list, size_t count) { firmware[braille] = list; firmware_count[braille] = count; }
static BrtRuntime *const fake = (BrtRuntime *)1;

int main(int argc, char **argv) {
    if (argc < 2) return 2;
    /* sw-versions. */
    char versions[4096], product[32], version[32];
    snprintf(versions, sizeof versions, "%s/sw-versions", argv[1]);
    FILE *f = fopen(versions, "w"); fputs("NLS_eReader 3.1.0_build4432\nother 1\n", f); fclose(f);
    CHECK(bread_device_firmware(versions, product, sizeof product, version, sizeof version) == 0);
    CHECK(!strcmp(product, "NLS_eReader") && !strcmp(version, "3.1.0_build4432"));
    f = fopen(versions, "w"); fputs("Braille_Reader    2.6.0_build5120\n", f); fclose(f);
    CHECK(bread_device_firmware(versions, product, sizeof product, version, sizeof version) == 0);
    CHECK(!strcmp(product, "Braille_Reader") && !strcmp(version, "2.6.0_build5120"));
    CHECK(bread_device_firmware("/nonexistent", product, sizeof product, version, sizeof version) == -1 && !product[0]);
    /* The device. */
    BreadDevice device; memset(&device, 0, sizeof device); device.size = sizeof device;
    CHECK(bread_device_query(fake, versions, &device) == 0);
    CHECK(device.model == 3 && !strcmp(device.name, "_HWBT20") && !strcmp(device.language, "en_US"));
    CHECK(!strcmp(device.product, "Braille_Reader") && !strcmp(device.version, "2.6.0_build5120"));
    model = "_NLSBR20"; language = NULL;
    CHECK(bread_device_query(fake, versions, &device) == 0 && device.model == 5 && !device.language[0]);
    model = "_SOMETHING_ELSE_LONGER"; language = "da_DK";
    CHECK(bread_device_query(fake, versions, &device) == 0 && device.model == 0 && strlen(device.name) == 15);
    CHECK(bread_device_query(NULL, "/nonexistent", &device) == 0 && !device.name[0] && !device.product[0]);
    BreadDevice small; memset(&small, 0, sizeof small); small.size = sizeof small - 1;
    CHECK(bread_device_query(fake, versions, &small) == -1);
    /* Encodings: none where the firmware's list is unavailable, or with no firmware. */
    BreadEncoding e[8];
    CHECK(bread_device_encodings(fake, 0, e, 8) == 0 && bread_device_encodings(fake, 1, e, 8) == 0);
    CHECK(bread_device_encodings(NULL, 0, e, 8) == 0);
    CHECK(bread_device_encodings(fake, 0, NULL, 1) == -1);
    /* The firmware's own list: its names and order, labels from the catalog, the value where it has
     * none; a count beyond capacity. */
    static const Entry text[] = {{"ISO-8859-2", "Mess_ISO-8859-2"}, {"UTF-16", "Mess_UTF-16"}, {"UTF-8", "Mess_UTF-8"},
                                 {"Windows-1250", "Mess_Windows-1250"}};
    static const Entry brf[] = {{"ISO-8859-15", "Mess_ISO-8859-15"}, {"UTF-8", "Mess_DefaultBrfEncoding"},
                                {"danish", "Mess_Danish"}};
    set_firmware(0, text, 4); set_firmware(1, brf, 3);
    CHECK(bread_device_encodings(fake, 0, e, 8) == 4);
    CHECK(!strcmp(e[0].value, "ISO-8859-2") && !strcmp(e[0].label, "ISO-8859-2") && !strcmp(e[2].value, "UTF-8") &&
          !strcmp(e[2].label, "utf 8") && !strcmp(e[3].value, "Windows-1250"));
    CHECK(bread_device_encodings(fake, 0, e, 1) == 4 && !strcmp(e[0].value, "ISO-8859-2"));
    CHECK(bread_device_encodings(fake, 0, NULL, 0) == 4);
    CHECK(bread_device_encodings(fake, 1, e, 8) == 3);
    CHECK(!strcmp(e[1].value, "UTF-8") && !strcmp(e[1].label, "default BRF encoding") && !strcmp(e[2].value, "danish") &&
          !strcmp(e[2].label, "danish"));
    /* The text list does not change the BRF one's strings. */
    CHECK(bread_device_encodings(fake, 0, NULL, 0) == 4 && !strcmp(e[1].label, "default BRF encoding"));
    /* A call that fails part way keeps the entries before it, as the picker does. */
    fail_at = 2;
    CHECK(bread_device_encodings(fake, 0, e, 8) == 2 && !strcmp(e[1].value, "UTF-16"));
    fail_at = (size_t)-1;
    /* At most 16 entries. */
    static Entry many[20]; static char names[20][16];
    for (int i = 0; i < 20; i++) { snprintf(names[i], sizeof names[i], "E%02d", i); many[i] = (Entry){names[i], names[i]}; }
    set_firmware(0, many, 20);
    CHECK(bread_device_encodings(fake, 0, e, 8) == 16 && !strcmp(e[7].value, "E07") && !strcmp(e[7].label, "E07"));
    /* An empty list gives none. */
    set_firmware(0, text, 0);
    CHECK(bread_device_encodings(fake, 0, e, 8) == 0);
    bread_device_forget();
    if (failures) { fprintf(stderr, "%d failures\n", failures); return 1; }
    fprintf(stderr, "device tests passed\n");
    return 0;
}
