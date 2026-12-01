/* bread-settings: extension interface of the Settings host in bread-menuext.
 *
 * The host (/opt/lib/bread-menuext/bread-settings.so) is the only library that
 * interposes the stock SystemSettings program. It runs only in a SystemSettings
 * whose executable and toolkit libraries match a pinned firmware, and it tells
 * plugins about the toolkit calls they would otherwise have to interpose.
 *
 * A plugin is a shared library named by a registration file:
 *
 *     /opt/etc/bread-menu/settings.d/NAME.conf
 *         type=plugin
 *         library=/opt/lib/PACKAGE/NAME.so
 *
 * Both files must be root-owned regular files that group and others cannot
 * write. The host loads the library once per process and calls
 * bread_settings_init(). A plugin returns NULL to stay out of this process.
 *
 * Every callback runs in the toolkit thread with the host's lock held. Calls
 * a plugin makes into the toolkit through its own symbol lookup (dlopen of
 * libBaseApp.so with RTLD_NOLOAD, then dlsym) do not re-enter the host.
 *
 * Events cover every Container in the process, including pages the host and
 * other plugins build; a plugin ignores pages it does not know. Pointers are
 * valid for the duration of the call only.
 *
 * Compatibility: BREAD_SETTINGS_ABI changes only for incompatible changes.
 * New callbacks are appended to the table; a plugin sets size to the size of
 * the table it was built with, and the host treats callbacks it does not
 * know about, or a plugin did not provide, as absent (NULL).
 */
#ifndef BREAD_SETTINGS_H
#define BREAD_SETTINGS_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define BREAD_SETTINGS_ABI 1

/* The pinned firmware this SystemSettings belongs to. */
enum bread_settings_profile {
    BREAD_SETTINGS_NLS = 1,     /* NLS eReader 3.0.1: string titles */
    BREAD_SETTINGS_NLS31 = 2,   /* NLS eReader 3.1.0: HWLabel titles */
    BREAD_SETTINGS_BRAILLE = 3  /* Braille Reader 2.6.0: string titles */
};

struct bread_settings_plugin {
    unsigned abi;   /* BREAD_SETTINGS_ABI */
    unsigned size;  /* sizeof(struct bread_settings_plugin) */
    /* A Container was constructed. title is its plain text; parent is NULL for
     * the root page, whose title is "Setting container". With the base-object
     * constructor (C2), page is the Container part of an object still being built. */
    void (*container_created)(void *page, const char *title, void *app, void *parent);
    /* A prompt was added to page (any addPrompt overload), after the native call. */
    void (*prompt_added)(void *page);
    /* page is about to be cleared (Container::clear). */
    void (*container_cleared)(void *page);
    /* page is about to be destroyed (Container destructor). */
    void (*container_destroyed)(void *page);
    /* app is about to show page (BaseApp::setCurrentContainer, either overload).
     * Return nonzero when the plugin has shown something else instead; the host
     * then skips the native call and the remaining plugins. */
    int (*show)(void *app, void *page);
};

/* The table of ABI 1 as first published: the smallest size the host accepts. */
#define BREAD_SETTINGS_PLUGIN_SIZE_1 (offsetof(struct bread_settings_plugin, show) + sizeof(void (*)(void)))

/* Exported by each plugin. Called once, after the firmware pins have passed. */
const struct bread_settings_plugin *bread_settings_init(unsigned abi, int profile);

#ifdef __cplusplus
}
#endif
#endif
