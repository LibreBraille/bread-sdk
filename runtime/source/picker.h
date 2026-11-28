#ifndef BREAD_PICKER_H
#define BREAD_PICKER_H
/* The runtime's file helpers and file picker (picker.c), behind the bread_app_file_* calls in
 * app.c. Internal: not installed, not part of app.h. Everything runs on the opening thread. */
#include "app.h"
#ifdef __cplusplus
extern "C" {
#endif
/* The picker's own screens use these ids; app.c refuses them for the app's (BRT_NO_PARENT, the
 * one above, is no screen). */
#define BREAD_PICKER_FIRST_ID 0xFFFFFF00u
#define BREAD_PICKER_LAST_ID 0xFFFFFFFEu
/* One directory entry as listed: NAME its raw bytes, IS_DIR after following symlinks. */
typedef struct {char *name;int is_dir;int64_t size,mtime;long mtime_ns;} BreadPickEntry;
/* What the helpers and the picker do with the file system and the firmware. The runtime's own
 * (bread_picker_platform) uses POSIX and the native runtime; the host tests replace it. Paths
 * have no trailing slash. A NULL function uses the built-in (POSIX or the firmware's rules). */
typedef struct {
 void *user;
 const char *internal_root,*documents,*sort_file,*mounts;
 /* Every entry of DIR but "." and "..", with stat(): 0, or -1 with errno. Free with
  * bread_picker_free_entries. */
 int (*list)(void*,const char *dir,BreadPickEntry **out,size_t *count);
 /* BREAD_NAME_*, or -1 when the firmware's rules are unavailable (the built-in ones apply). */
 int (*name_check)(void*,const char *name);
 /* The firmware's getDevices XML, like snprintf; -1 unavailable. */
 int (*devices)(void*,char *xml,size_t size);
 /* 1 once after a medium came or went, 0 none, -1 not watched (the mounts file is watched). */
 int (*devices_changed)(void*);
 /* The user's date and time of T, like snprintf; -1 (a fixed format then). */
 int (*date_time)(void*,int64_t t,char *buffer,size_t size);
 /* ID as the firmware shows it, its plural form for N (0: the singular, gettext), like snprintf. */
 int (*translate)(void*,const char *id,unsigned long n,char *buffer,size_t size);
 /* 0, or -1 with errno. */
 int (*rename)(void*,const char *from,const char *to);
 int (*remove)(void*,const char *path,int recursive);
 /* Encoding INDEX of the firmware's text encodings, or with BRAILLE its braille ones, in their
  * order: its message id in ID and name in NAME, 1; 0 past the last; -1 unavailable (the built-in
  * ones apply). */
 int (*encodings)(void*,int braille,size_t index,char *id,size_t id_size,char *name,size_t name_size);
} BreadPickPlatform;
const BreadPickPlatform *bread_picker_platform(BrtRuntime *);
const char *bread_picker_error(void);
void bread_picker_free_entries(BreadPickEntry *,size_t count);
/* The helpers behind bread_app_file_name, bread_app_file_sort, bread_app_set_file_sort,
 * bread_app_storage and bread_app_file_alias. */
int bread_picker_name(const BreadPickPlatform *,const char *name);
int bread_picker_name_rule(const char *name);
int bread_picker_sort(const BreadPickPlatform *);
int bread_picker_set_sort(const BreadPickPlatform *,int order);
int bread_picker_storage(const BreadPickPlatform *,size_t index,char *path,size_t path_size,char *label,
 size_t label_size,unsigned *flags);
int bread_picker_alias(const BreadPickPlatform *,const char *path,char *buffer,size_t size);
/* THE FILE PICKER behind bread_app_pick_file. It owns SCREEN's container and its own (reserved ids)
 * over it; app.c keeps SCREEN on its stack and routes every event for them here. */
typedef struct BreadPicker BreadPicker;
/* Validate REQUEST, then create and show SCREEN: 0 or 1 as brt_show_container, or -1. */
int bread_picker_open(BreadPicker **,BrtRuntime *,const BreadPickPlatform *,uint32_t screen,const BreadPick *request);
void bread_picker_free(BreadPicker *);
uint32_t bread_picker_screen(const BreadPicker *);
/* Whether the picker is still open (not answered or released). */
int bread_picker_is_open(const BreadPicker *);
/* Whether CONTAINER is SCREEN or one of the picker's own, while it is open. */
int bread_picker_owns(const BreadPicker *,uint32_t container);
/* An event for one of its containers: 0 nothing for the app; 1 OUT to report; 2 OUT (the answer)
 * to report, the picker's own screens destroyed: pop SCREEN. */
int bread_picker_take(BreadPicker *,const BrtEvent *,BreadEvent *out);
/* Once per poll: deferred listings, focus returning, storage media coming and going. */
void bread_picker_tick(BreadPicker *);
/* Destroy the picker's own screens (SCREEN is app.c's to destroy); it is closed from then on. */
void bread_picker_release(BreadPicker *);
int bread_picker_answered(const BreadPicker *);
int bread_picker_path(const BreadPicker *,char *buffer,size_t size);
int bread_picker_picked(const BreadPicker *,BreadPicked *);
int bread_picker_text(const BreadPicker *,int what,char *buffer,size_t size);
/* The rename or delete reported last, until bread_picker_forget_change: its kind, 0 none, -1. */
int bread_picker_change(const BreadPicker *,char *from,size_t from_size,char *to,size_t to_size);
void bread_picker_forget_change(BreadPicker *);
#ifdef BREAD_PICKER_TESTING
/* Host tests: the platform bread_picker_platform returns instead of the runtime's. */
extern const BreadPickPlatform *bread_picker_test_platform;
#endif
#ifdef __cplusplus
}
#endif
#endif
