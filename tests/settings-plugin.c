/* Test plugin for bread-settings: logs every event, and with UI_PLUGIN_CLAIM
 * set it handles the show of the page titled "Other" itself. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "bread-settings.h"

static void *other;
static const void *root;

static void say(const char *event, const void *page) {
    const char *path = getenv("UI_PLUGIN_LOG");
    FILE *f = path ? fopen(path, "a") : NULL;
    if (!f) return;
    fprintf(f, "%s %s\n", event, page == root ? "root" : page == other ? "other" : "page");
    fclose(f);
}
static void created(void *page, const char *title, void *app, void *parent) {
    (void)app;
    if (!parent && !strcmp(title, "Setting container")) root = page;
    if (!strcmp(title, "Other")) other = page;
    say(parent ? "created-child" : "created", page);
}
static void added(void *page) { say("added", page); }
static void cleared(void *page) { say("cleared", page); }
static void destroyed(void *page) { say("destroyed", page); if (page == root) root = NULL; }
static int show(void *app, void *page) {
    (void)app;
    say("show", page);
    return page == other && getenv("UI_PLUGIN_CLAIM") != NULL;
}

static struct bread_settings_plugin plugin = {
    BREAD_SETTINGS_ABI, sizeof(struct bread_settings_plugin), created, added, cleared, destroyed, show,
};

const struct bread_settings_plugin *bread_settings_init(unsigned abi, int profile) {
    const char *path = getenv("UI_PLUGIN_LOG");
    FILE *f = path ? fopen(path, "a") : NULL;
    if (f) { fprintf(f, "init %u %d\n", abi, profile); fclose(f); }
    if (getenv("UI_PLUGIN_DECLINE")) return NULL;
    if (getenv("UI_PLUGIN_SIZE")) plugin.size = (unsigned)atoi(getenv("UI_PLUGIN_SIZE"));
    if (getenv("UI_PLUGIN_ABI")) plugin.abi = (unsigned)atoi(getenv("UI_PLUGIN_ABI"));
    return abi == BREAD_SETTINGS_ABI ? &plugin : NULL;
}
