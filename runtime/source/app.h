#ifndef BREAD_APP_H
#define BREAD_APP_H
#include "native_runtime.h"
#ifdef __cplusplus
extern "C" {
#endif
typedef struct BreadApp BreadApp;
#define BREAD_APP_ABI_VERSION 1
unsigned bread_app_abi_version(void);
typedef struct {const char *name,*service_name;int activity;size_t width;} BreadAppOptions;
typedef struct {const char *text,*speech_text;int computer;size_t pan;unsigned long context;int busy,percent;
 /* Cursor is a visible cell offset. Idle frames allow the content viewport;
  * busy frames restrict it to actual translated text, excluding indicators. */
 size_t cursor;int cursor_visible;} BreadAppFrame;
int bread_app_cells(void);
int bread_app_probe(void);
BreadApp *bread_app_open(const BreadAppOptions *);
int bread_app_surface(BreadApp *,uint64_t view_id,unsigned flags);
int bread_app_poll(BreadApp *,int milliseconds,BrtInput *);
int bread_app_state(BreadApp *,BrtState *);
/* Launch argument from the firmware's own argument parser, exactly as stock apps
 * receive it. Baker's file-manager launches use key "content" with the file's
 * path. Read it once when bread_app_poll reports the BRT_INPUT_STATE focus
 * change that follows the launch (if a native dialog was showing, the change
 * when it returns to the app); later focus changes, such as returning from a
 * native dialog, report no argument. A relaunch, even with the same argument,
 * is a new focus change with the argument again. 1 copied the NUL-terminated
 * value; 0 no such key for this focus change (or not focused); -1 error, see
 * bread_app_error (a capacity below the value length + 1 names the size needed).
 * Needs bread-app-runtime >= 0.2-6; BREAD_APP_ABI_VERSION stays 1, so depend on the package version. */
int bread_app_argument(BreadApp *,const char *key,char *value,size_t capacity);
int bread_app_present(BreadApp *,const BreadAppFrame *,size_t *extent,size_t *occupied);
size_t bread_app_content_width(BreadApp *,int busy,int percent);
int bread_app_backtranslate(BreadApp *,unsigned dots,uint32_t *,size_t);
int bread_app_home(BreadApp *);
/* Move focus to another running menu activity, such as a packaged application. */
int bread_app_focus(BreadApp *,int activity);
/* 0 closed; 1 native handlers still unwinding, poll and retry. */
int bread_app_close(BreadApp *);
const char *bread_app_error(void);
#ifdef __cplusplus
}
#endif
#endif
