/* Host test of device.c (bread_app_device) over a fake firmware with a model name and a system
 * language. ARGV[1] is a scratch directory for sw-versions files. */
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
    if (failures) { fprintf(stderr, "%d failures\n", failures); return 1; }
    fprintf(stderr, "device tests passed\n");
    return 0;
}
