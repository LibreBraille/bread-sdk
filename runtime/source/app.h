#ifndef BREAD_APP_H
#define BREAD_APP_H
#include "native_runtime.h"
#ifdef __cplusplus
extern "C" {
#endif
typedef struct BreadApp BreadApp;
#define BREAD_APP_ABI_VERSION 2
unsigned bread_app_abi_version(void);
/* BREAD_APP_WIDGETS: the root screen (0) is a list of native rows and widgets instead of the
 * braille surface; bread_app_surface/present do not apply to it. */
enum {BREAD_APP_WIDGETS=1};
typedef struct {const char *name,*service_name;int activity;size_t width;unsigned flags;} BreadAppOptions;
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
int bread_app_present(BreadApp *,const BreadAppFrame *,size_t *extent,size_t *occupied);
size_t bread_app_content_width(BreadApp *,int busy,int percent);
int bread_app_backtranslate(BreadApp *,unsigned dots,uint32_t *,size_t);
int bread_app_home(BreadApp *);
/* Move focus to another menu activity, such as a packaged application. */
int bread_app_focus(BreadApp *,int activity);
/* SCREENS (ABI 2). The app's UI is a stack: screen 0 is the root (the surface, or a widget list
 * with BREAD_APP_WIDGETS), and the app pushes screens of native widgets and the firmware's
 * dialogs over it with ids of its choosing (unique among open screens). The top one shows from
 * the next bread_app_poll, with whatever was added to it in the same turn.
 * Exit (Space+E) closes the top screen, unless it was pushed with BREAD_SCREEN_MANUAL_BACK:
 * then the app gets BREAD_EVENT_BACK and decides (bread_app_pop). Exit while a text field is
 * being edited cancels the edit instead. A closed, answered or dismissed screen is popped and
 * reported; bread_app_pop closes a screen, and every screen above it, without a report.
 * While a widget screen shows, a surface root is covered: bread_app_poll reports a state change
 * when it is uncovered, as for any focus change. */
enum {BREAD_SCREEN_MANUAL_BACK=1};
int bread_app_push(BreadApp *,uint32_t screen,unsigned flags);
/* A message: one row of text, dismissed by any key but panning, or after TIMEOUT_MS (0: never).
 * FEEDBACK is a firmware sound played as it shows (0 none, 6 error beep, 19 completed...). */
int bread_app_message(BreadApp *,uint32_t screen,const char *text,unsigned timeout_ms,int feedback);
/* The firmware's question dialog: Enter on CONFIRM answers 1, on CANCEL or Exit 0. */
int bread_app_ask(BreadApp *,uint32_t screen,const char *question,const char *confirm,const char *cancel,int feedback);
/* A list of choices; choosing one answers with its row id and index. */
int bread_app_ask_choice(BreadApp *,uint32_t screen,const BrtRow *rows,size_t count,size_t initial);
/* Long read-only text to read through (the firmware's document reader); Exit closes it. */
int bread_app_document(BreadApp *,uint32_t screen,const char *text);
/* The firmware's wait screen while the app works (see brt_create_wait): FLAGS BRT_WAIT_PERCENT,
 * BRT_WAIT_STEP. Pop it when the work is done; Exit closes it (BREAD_EVENT_CLOSED), which the
 * app may treat as cancelling the work. */
int bread_app_wait(BreadApp *,uint32_t screen,const char *message,unsigned flags);
int bread_app_set_wait(BreadApp *,uint32_t screen,const char *message);
int bread_app_progress(BreadApp *,uint32_t screen,unsigned done,unsigned total);
int bread_app_step(BreadApp *,uint32_t screen,const char *text);
int bread_app_pop(BreadApp *,uint32_t screen);
/* The top screen's id. */
uint32_t bread_app_top(BreadApp *);
/* Events from widget screens, gathered by bread_app_poll: read them all after each poll.
 *   ACTIVATED  screen, row: an action row, a toggle flip, a text-field commit, a choice change
 *   BACK       screen: Exit on the root or on a screen pushed with BREAD_SCREEN_MANUAL_BACK
 *   CLOSED     screen, value 0 by the user / 1 a message's timeout: popped
 *   ANSWERED   screen, row, value: a question's answer (1/0), or a choice's row id and index:
 *              popped
 *   FOCUSED    screen, row, value: the row (id) now focused on the display, and its index */
enum BreadEventKind{BREAD_EVENT_ACTIVATED=1,BREAD_EVENT_BACK,BREAD_EVENT_CLOSED,BREAD_EVENT_ANSWERED,BREAD_EVENT_FOCUSED};
typedef struct {enum BreadEventKind kind;uint32_t screen,row;int32_t value;} BreadEvent;
/* 1 an event, 0 none. */
int bread_app_event(BreadApp *,BreadEvent *);
/* ROWS AND WIDGETS of a list screen (the widget root, or one from bread_app_push); see the
 * matching brt_* calls in native_runtime.h. Live: they apply to a showing screen at once. */
int bread_app_rows(BreadApp *,uint32_t screen,const BrtRow *rows,size_t count);
int bread_app_label(BreadApp *,uint32_t screen,size_t row,const char *text);
int bread_app_insert_row(BreadApp *,uint32_t screen,size_t index,uint32_t id,const char *label);
int bread_app_remove_row(BreadApp *,uint32_t screen,size_t index);
int bread_app_cursor(BreadApp *,uint32_t screen,size_t row);
int bread_app_add_toggle(BreadApp *,uint32_t screen,uint32_t id,const char *label,const char *on,const char *off,int initial);
int bread_app_set_toggle(BreadApp *,uint32_t screen,uint32_t id,int state);
int bread_app_toggle_state(BreadApp *,uint32_t screen,uint32_t id);
int bread_app_add_text(BreadApp *,uint32_t screen,uint32_t id,const char *label,const char *initial,unsigned flags);
int bread_app_set_text(BreadApp *,uint32_t screen,uint32_t id,const char *value);
int bread_app_text_value(BreadApp *,uint32_t screen,uint32_t id,char *buffer,size_t size);
int bread_app_add_choice(BreadApp *,uint32_t screen,uint32_t id,const char *label,const char *const *options,size_t count,size_t initial);
int bread_app_set_choice(BreadApp *,uint32_t screen,uint32_t id,size_t index);
int bread_app_choice_value(BreadApp *,uint32_t screen,uint32_t id);
/* Status rows (see brt_add_status): FLAGS BRT_STATUS_DIFF; ANNOUNCE speaks a focused row's update. */
int bread_app_add_status(BreadApp *,uint32_t screen,uint32_t id,const char *text,unsigned flags);
int bread_app_set_status(BreadApp *,uint32_t screen,uint32_t id,const char *text,int announce);
/* A toast from the firmware's notification centre, shown over whatever is current, also while
 * the app is in the background (see brt_toast): FLAGS BRT_TOAST_FLUSH, BRT_TOAST_LOG. */
int bread_app_toast(BreadApp *,const char *text,int feedback,unsigned flags);
/* 0 closed; 1 native handlers still unwinding, poll and retry. */
int bread_app_close(BreadApp *);
const char *bread_app_error(void);
#ifdef __cplusplus
}
#endif
#endif
