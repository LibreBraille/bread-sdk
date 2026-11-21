#ifndef BREAD_NATIVE_RUNTIME_H
#define BREAD_NATIVE_RUNTIME_H
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
typedef struct BrtRuntime BrtRuntime;
typedef struct { uint32_t id; const char *label; } BrtRow;
typedef struct { uint64_t generation; int focused; int root_current;
    unsigned native_depth, focus_transition; uint64_t focus_epoch; } BrtState;
enum BrtSurfaceFlags { BRT_CAN_BACK=1, BRT_DISMISS_ANY=2, BRT_RAW_TERMINAL=4, BRT_EDITING=8 };
typedef struct { unsigned flags; } BrtSurfaceOptions;
enum BrtInputKind { BRT_INPUT_COMMAND=1, BRT_INPUT_TEXT=2, BRT_INPUT_RAW=3, BRT_INPUT_STATE=4,
    BRT_INPUT_ROUTE=5 };
enum BrtCommand { BRT_COMMAND_NONE=0, BRT_COMMAND_PREVIOUS, BRT_COMMAND_NEXT,
    BRT_COMMAND_FIRST, BRT_COMMAND_LAST, BRT_COMMAND_SELECT, BRT_COMMAND_BACK,
    BRT_COMMAND_PAN_LEFT, BRT_COMMAND_PAN_RIGHT, BRT_COMMAND_DISMISS,
    BRT_COMMAND_BACKSPACE, BRT_COMMAND_DELETE, BRT_COMMAND_TAB };
typedef struct { enum BrtInputKind kind; enum BrtCommand command;
    unsigned char type, state, aux, source; uint32_t value; uint64_t generation,focus_epoch; } BrtInput;
/* ROUTE value is a zero-based physical cell index. The surface consumer checks
 * its current width and occupied cells. RAW retains normalized terminal metadata;
 * duplicate type0 reports and non-ordinary releases never reach a C surface. */
/* Pure file inspection. It neither loads vendor code nor connects to D-Bus. */
const char *brt_probe(const char *library_directory);
/* Construction has native configuration/service side effects; never implicit. */
BrtRuntime *brt_open(const char *library_directory, const char *name, int activity);
int brt_claim_name(BrtRuntime *, const char *service_name);
/* Call public methods on the opening thread. Native keys run on a vendor worker;
 * focus callbacks run on the bus dispatcher. Snapshot locks never cover vendor
 * calls.
 * Widget updates (brt_set_rows, brt_set_label, brt_set_cursor, and the brt_add_* / brt_set_*
 * calls for toggles, text fields and choices) work
 * before and after start, including on the visible screen. Each is validated when
 * called, then applied in call order on this thread whenever no native callback is in
 * flight: 0 = applied now, 1 = queued (brt_poll / brt_poll_input apply it), -1 = invalid
 * or failed (brt_error; a failure of a queued update is reported by the poll that applied
 * it). A visible change redraws the focused row; rows it removes are freed after a grace
 * period, since a vendor thread may still be finishing work on one. */
/* SCREENS. The app's UI is a stack of native screens. Screen 0 is the root list, which always
 * exists and never closes. The app pushes more with ids of its choosing (unique among open
 * screens); the top one is shown. Kinds:
 *   list     rows and widgets, like the root (brt_push_screen)
 *   message  one row of text; any key but panning dismisses it, or an optional timeout
 *   menu     rows; choosing one answers the menu and closes it (like the firmware's askChoice)
 *   question the firmware's QuestionDialog: the question, a confirm row and a cancel row
 * Exit (Space+E) closes a pushed list or menu, unless a text field on it is being edited (Exit
 * then cancels the edit). A list pushed with BRT_SCREEN_MANUAL_BACK reports BRT_EVENT_BACK
 * instead and stays, for an SDK that decides what back means. User-initiated closes happen at
 * once, on the firmware's key thread, as the firmware closes its own sub-lists; closing the top
 * screen shows the one below. Pushes and brt_pop_screen are queued live updates like the others.
 * A pushed screen is shown by the next brt_poll / brt_poll_event / brt_poll_input, so the rows
 * and widgets added in the same turn are in place when it is first drawn and spoken.
 *
 * Widget calls (brt_set_rows ... brt_choice_value) act on the TARGET screen: the root, or the
 * list screen most recently pushed or selected. Once the target closes they fail until another
 * screen is selected. Row and widget ids only need to be unique within a screen. */
enum BrtScreenFlags { BRT_SCREEN_MANUAL_BACK = 1 };
int brt_push_screen(BrtRuntime *, uint32_t screen, const char *title, unsigned flags);
/* TIMEOUT_MS 0 = until a key. FEEDBACK is a firmware FeedbackType sound played as it opens, as
 * the firmware's own messages do: 0 none, 6 error beep, 8 invalid key, 19 completed, 22 default. */
int brt_push_message(BrtRuntime *, uint32_t screen, const char *text, unsigned timeout_ms, int feedback);
/* Enter on the confirm row answers 1; Enter on the cancel row or Exit answers 0. The labels are
 * the app's (the firmware's own "Mess_Confirm"/"Mess_Cancel" keys are not translated for it). */
int brt_push_question(BrtRuntime *, uint32_t screen, const char *question, const char *confirm,
                      const char *cancel, int feedback);
/* ROWS are the options (row id, label); the cursor starts on INITIAL < COUNT. */
int brt_push_menu(BrtRuntime *, uint32_t screen, const char *title, const BrtRow *rows, size_t count,
                  size_t initial);
/* Close a screen from the app (any but the root, not only the top). Not reported. */
int brt_pop_screen(BrtRuntime *, uint32_t screen);
/* Make a list screen the target of widget calls. Immediate (0) or -1. */
int brt_select_screen(BrtRuntime *, uint32_t screen);
/* EVENTS (brt_poll_event):
 *   ACTIVATED  screen, row: an action row, a toggle flip, a text-field commit, a choice change
 *   BACK       screen: Exit on a list pushed with BRT_SCREEN_MANUAL_BACK
 *   CLOSED     screen, value BRT_CLOSED_BY_USER / BRT_CLOSED_BY_TIMEOUT: the user closed a list,
 *              menu or message, or a message timed out (closes by brt_pop_screen are not reported)
 *   ANSWERED   screen, row, value: a menu's chosen row id and its index, or a question's answer
 *              (1 confirm, 0 cancel or Exit; row 0); the screen has closed
 * brt_poll returns only ACTIVATED rows and discards the other kinds; use one or the other. */
enum BrtEventKind { BRT_EVENT_ACTIVATED = 1, BRT_EVENT_BACK, BRT_EVENT_CLOSED, BRT_EVENT_ANSWERED };
enum BrtCloseReason { BRT_CLOSED_BY_USER = 0, BRT_CLOSED_BY_TIMEOUT = 1 };
typedef struct { enum BrtEventKind kind; uint32_t screen; uint32_t row; int32_t value; } BrtEvent;
int brt_poll_event(BrtRuntime *, int milliseconds, BrtEvent *);
/* Replace every row; toggles, text fields and choices are removed too. The cursor keeps its position, clamped. */
int brt_set_rows(BrtRuntime *, const BrtRow *, size_t);
int brt_set_label(BrtRuntime *, size_t, const char *);
/* Append a native ToggleValuePrompt row after the brt_set_rows actions, in their container
 * (a fresh brt_set_rows clears toggles too); ids must be unique. on_label/off_label are the
 * value text for the two states; initial != 0 starts in the first (on) state. Activating
 * the row (Enter) flips the state, refreshes the native display, and reports the row id
 * through brt_poll, exactly like an action row; read the new state with brt_toggle_state.
 * Returns -1 and sets brt_error on a firmware profile whose ToggleValuePrompt ABI is not
 * yet characterized. */
int brt_add_toggle(BrtRuntime *, uint32_t id, const char *label,
                   const char *on_label, const char *off_label, int initial);
/* Set a toggle row's state from the application (1 = first/on). Not reported by brt_poll. */
int brt_set_toggle(BrtRuntime *, uint32_t id, int state);
/* Text field: a native EditPrompt row, "label: value", appended like a toggle. Enter starts
 * editing (typing goes straight to the firmware's editor); Enter again commits, leaves edit
 * mode and reports the row id through brt_poll; Exit while editing cancels and restores the
 * last committed value. Ids share one space with toggles and choices. */
enum BrtTextFlags {
    BRT_TEXT_SILENT = 1,  /* no speech echo of typing or the value (braille still shows it) */
    BRT_TEXT_NUMERIC = 2  /* the firmware refuses to commit anything but digits 0-9 */
};
int brt_add_text(BrtRuntime *, uint32_t id, const char *label, const char *initial, unsigned flags);
/* Replace the value. Fails (through brt_poll if queued) while the user is editing the field. */
int brt_set_text(BrtRuntime *, uint32_t id, const char *value);
/* The last committed value (UTF-8): copies up to SIZE-1 bytes and a NUL into BUFFER (which may
 * be NULL when SIZE is 0) and returns the full length, or -1. Uncommitted typing is not seen. */
int brt_text_value(BrtRuntime *, uint32_t id, char *buffer, size_t size);
/* Choice row: a native MultipleValuePrompt, "label: option". Enter opens the firmware's list
 * of the COUNT options with the current one focused; choosing one closes it and reports the
 * row id through brt_poll (Exit closes it unchanged). INITIAL < COUNT. */
int brt_add_choice(BrtRuntime *, uint32_t id, const char *label, const char *const *options,
                   size_t count, size_t initial);
/* Select option INDEX from the application. Not reported by brt_poll. */
int brt_set_choice(BrtRuntime *, uint32_t id, size_t index);
/* The selected option index, or -1. Reflects applied updates only. */
int brt_choice_value(BrtRuntime *, uint32_t id);
/* Put the cursor on row INDEX (0-based in display order: the action rows, then appended
 * widgets in the order added). When the app is in front, the row is shown and announced. */
int brt_set_cursor(BrtRuntime *, size_t index);
/* Current state of a toggle row by id: 1 = first/on, 0 = second/off, -1 unknown/error.
 * Reflects applied updates only. */
int brt_toggle_state(BrtRuntime *, uint32_t id);
int brt_state(BrtRuntime *, BrtState *);
/* Native toolkit cache revision, including language/profile/table changes. */
int brt_translation_revision(BrtRuntime *, uint32_t *);
int brt_start(BrtRuntime *); /* The explicit Baker registration boundary. */
/* Generic semantic surface mode; native framework continues to manage globals and
 * native dialogs. No model callbacks run on vendor threads. Pending inputs are
 * invalidated by a surface change or focus loss; generation is assigned on poll. */
int brt_set_surface(BrtRuntime *, const BrtSurfaceOptions *);
int brt_poll_input(BrtRuntime *, int milliseconds, BrtInput *);
/* 1 applied, 0 deferred/stale, -1 invalid/error. No native RPC holds a state lock. */
int brt_surface_write(BrtRuntime *, uint64_t lease, const uint8_t *cells, size_t width);
int brt_speak(BrtRuntime *, uint64_t lease, const char *text);
int brt_home(BrtRuntime *);
int brt_focus(BrtRuntime *, int activity);
int brt_poll(BrtRuntime *, int milliseconds, uint32_t *activated_row);
void brt_close(BrtRuntime *);
/* 0 destroyed, 1 close deferred until in-flight native callbacks unwind, -1 error.
 * A deferred runtime may still pump native focus ACKs; app events are suppressed. */
int brt_try_close(BrtRuntime *);
const char *brt_error(void);
#ifdef __cplusplus
}
#endif
#endif
