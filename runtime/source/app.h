#ifndef BREAD_APP_H
#define BREAD_APP_H
#include "native_runtime.h"
#ifdef __cplusplus
extern "C" {
#endif
typedef struct BreadApp BreadApp;
#define BREAD_APP_ABI_VERSION 2
unsigned bread_app_abi_version(void);
/* With BREAD_APP_WIDGETS the root screen (0) is a list of native rows and widgets instead of the
 * braille surface, and bread_app_surface does not apply to it. Either kind of app can push surface
 * screens (bread_app_push_surface). */
enum {BREAD_APP_WIDGETS=1};
/* activity 0: the number in BREAD_ACTIVITY, which Baker sets for every registry application. A
 * name or service_name left NULL or "": the ones bread-menu's launcher sets in BREAD_APP_NAME and
 * BREAD_SERVICE (from bread-menuext 0.3-2 and runtime 0.3-7), the registry's name and
 * com.humanware.app.SERVICE. */
typedef struct {const char *name,*service_name;int activity;size_t width;unsigned flags;} BreadAppOptions;
/* One line of a surface, for screens the app draws itself (a terminal, a game, a custom control).
 * TEXT is translated with the user's braille settings (COMPUTER: computer braille) and panned by
 * PAN cells; SPEECH_TEXT (NULL: TEXT, "": silent) is spoken when it changes or CONTEXT does.
 * TEXT is translated by the firmware's braille translation service, with the table the firmware
 * uses for the display (the user's language and grade), or its computer braille table with
 * COMPUTER. It must be valid UTF-8 of at most 65536 bytes; each control character (tabs and line
 * breaks too) shows as a space. The frame keeps no position information: CURSOR, PAN and DOTS
 * are physical display cells after translation, not text positions. To place a cursor at a text
 * position or map a routing key back to text, translate with bread_app_braille (0.3-6) and draw
 * its cells as DOTS with TEXT "". A frame presented again
 * after any screen change is spoken again, even if unchanged.
 * Progress and status belong in widgets (a wait screen, progress or status rows). */
typedef struct {const char *text,*speech_text;int computer;size_t pan;unsigned long context;
 /* Cursor is a cell offset on the display; cursor_visible marks it with dots 7 and 8. */
 size_t cursor;int cursor_visible;
 /* NULL, or one byte per display cell (the full width, bread_app_cells): dots added to that cell
  * after translation and panning (bit 0 dot 1 ... bit 7 dot 8), to mark a selection or draw raw
  * cells. With TEXT "" the frame is these cells alone. */
 const uint8_t *dots;} BreadAppFrame;
int bread_app_cells(void);
int bread_app_probe(void);
/* On failure bread_app_open returns NULL with bread_app_error set, and leaves nothing for the app
 * to free or close. The app may call it again: a retry first finishes closing what the failed
 * attempt left (until then it fails with "prior failed open is still closing"), and activity 0
 * still means the number BREAD_ACTIVITY held, although the variable is removed at the first
 * attempt (from bread-app-runtime 0.3-5; before, a retry with activity 0 always failed with
 * "invalid app metadata"). One application per process; after bread_app_close returns 0 it may
 * open again. A failure late in opening can leave Baker believing the activity is running until
 * the process exits, so exit rather than retry in a loop. */
BreadApp *bread_app_open(const BreadAppOptions *);
/* VIEW_ID names what the root surface shows, for the app's own use; FLAGS are BrtSurfaceFlags.
 * Calling again with the same id and flags does nothing (0), so the app may call it every turn. A
 * different id or different flags discards every key not yet returned by bread_app_poll, without
 * a state change (bread_app_lost counts them), so change the view only between polls, after
 * handling its keys. It sets the root's flags only: a pushed surface keeps the flags it was pushed
 * with, and calling this while one is on top still discards its keys. Fails (-1) in a widget app,
 * and for flags this runtime does not know (BRT_RAW_CELLS, BRT_EDIT_KEYS and BRT_RECOVER_OVERFLOW
 * need bread-app-runtime 0.3-5), so setting a new flag also probes for it. */
int bread_app_surface(BreadApp *,uint64_t view_id,unsigned flags);
/* One input from the top screen, waiting up to MILLISECONDS for something to happen (a key, an
 * event, a firmware callback finishing, a bus message, a timeout due), or with -1 until something
 * does (runtime 0.3-7; see brt_poll_event): 1 an input, 0 none, -1 error. Keys are queued until
 * polled: while working rather than waiting here, poll at least every few hundred milliseconds.
 * A surface's inputs (see BrtInput in native_runtime.h for its fields):
 *   COMMAND  a navigation or editing command (BRT_COMMAND_*), VALUE the key's code
 *   TEXT     a typed character, VALUE a code point (see below)
 *   RAW      an unresolved key with BRT_RAW_TERMINAL, VALUE its code
 *   ROUTE    a routing key, VALUE the zero-based cell of the frame shown when it was pressed
 *            (see bread_app_input_frame)
 *   STATE    focus or the top screen changed: call bread_app_state and draw again. Also, opted
 *            into, after a translation change (bread_app_translation_revision) and a recovered
 *            input-queue overflow (BRT_RECOVER_OVERFLOW).
 * Typing on a surface: a typed braille cell arrives as TEXT whose VALUE is a Unicode code point.
 * The runtime looks the cell up in the device language's computer braille table, whatever grade
 * the user reads; a cell that the table spells with several characters arrives as several TEXT
 * inputs. A blank cell is ' '. Dot 8 alone arrives as BRT_COMMAND_SELECT and dot 7 alone as
 * BRT_COMMAND_BACKSPACE, as do Enter and Backspace where the keymap binds them. With BRT_EDITING
 * the firmware's editing keys also arrive as BRT_COMMAND_DELETE and BRT_COMMAND_TAB, and Space as
 * ' '. The user's contracted braille is not applied to typing: with BRT_RAW_CELLS (0.3-5) typed
 * cells arrive untranslated instead, as TEXT with VALUE U+2800 plus the dots (bit 0 dot 1 ... bit
 * 7 dot 8; dot 7 or dot 8 alone too, not rewritten to commands), to back-translate with
 * bread_app_backtranslate_cells. Combinations are unchanged. A cell's 0x10000 firmware bit is
 * cleared before any of this (from 0.3-5; before, such a cell arrived as an untranslated TEXT
 * 0x128xx).
 * Lost input: keys pressed while focus or the screen changes, or while bread_app_surface changes
 * the view, are dropped; more than 128 unread keys on a surface is fatal (every later poll fails
 * with "native input queue overflow", and the app must restart) unless the surface has
 * BRT_RECOVER_OVERFLOW (0.3-5), which drops them and reports STATE. bread_app_lost counts what was
 * dropped. */
int bread_app_poll(BreadApp *,int milliseconds,BrtInput *);
/* The descriptors to wait on with the app's own, and the time until the next poll is due in
 * TIMEOUT_MS (-1: none): see brt_poll_fds. Then bread_app_poll with 0. Runtime 0.3-7. */
int bread_app_poll_fds(BreadApp *,struct pollfd *fds,size_t cap,int *timeout_ms);
int bread_app_state(BreadApp *,BrtState *);
/* Launch argument from the firmware's own argument parser, exactly as stock apps
 * receive it. Baker's file-manager launches use key "content" with the file's
 * path. Read it once, when bread_app_poll reports the BRT_INPUT_STATE focus
 * change that follows the launch. This works whichever of the app's screens is on top (the
 * root, or a screen, dialog or surface it pushed). Only if a firmware screen that
 * is not the app's was showing does the argument wait for the change when focus returns to
 * one of the app's screens. The runtime sees that return at the next key or focus callback, or
 * the app's next screen change; a firmware screen that closes itself on a timer is noticed at
 * the next of those, as the state change is. Later focus changes, such as popping back to the root or
 * returning from a native dialog, report no argument. A relaunch, even with the same argument,
 * is a new focus change with the argument again. Returns 1 if it copied the NUL-terminated
 * value, 0 if there is no such key for this focus change (or the app is not focused), and -1 on
 * error (see bread_app_error; a capacity below the value length + 1 names the size needed).
 * ABI 1 runtimes have it from bread-app-runtime 0.2-6; ABI 2 runtimes from 0.3-2. */
int bread_app_argument(BreadApp *,const char *key,char *value,size_t capacity);
/* Draw the top screen when it is a surface (the root of a surface app, or a pushed surface) and
 * the app is in the foreground: 1 shown, 0 not now (draw again after the next state change), -1
 * never (TEXT NULL, not valid UTF-8, or over 65536 bytes; see bread_app_error; runtimes before
 * bread-app-runtime 0.3-5 return 0 for these too). Present after every poll: a present with
 * unchanged text is cheap (translations are cached and an identical frame is not written again),
 * and it translates again when the user's braille table changed. To keep ROUTE inputs matched to
 * what was shown, present at most once per poll, after handling that poll's input, or compare
 * bread_app_input_frame with bread_app_frame_serial. */
int bread_app_present(BreadApp *,const BreadAppFrame *,size_t *extent,size_t *occupied);
/* FRAME SERIALS (bread-app-runtime 0.3-5). bread_app_frame_serial is the serial of the last frame
 * written to the display (0 before any): read it right after bread_app_present to name the frame
 * the app mapped. An unchanged frame presented again keeps its serial. bread_app_input_frame is
 * the serial of the frame that was on the display when the input bread_app_poll last returned was
 * pressed (0 for a STATE input, or before any). A ROUTE input names a cell of that frame: if the
 * app may have presented another since, ignore or remap a route whose frame is older than the
 * one it mapped. */
uint64_t bread_app_frame_serial(BreadApp *);
uint64_t bread_app_input_frame(BreadApp *);
/* Inputs and widget events dropped since the app last asked (0 at first since bread_app_open):
 * keys typed during a focus, screen or surface change, keys left unread when bread_app_surface
 * changed the view, a full surface queue, a typed cell that could not be back-translated, and
 * cursor moves and keys dropped past the widget event limit. Reading clears it. 0.3-5. */
uint64_t bread_app_lost(BreadApp *);
/* The firmware's translation revision into REVISION: it changes when the braille table, grade or
 * language does, and on other display-profile changes. 0, or -1 (bread_app_error). The first call
 * also opts in: from then on bread_app_poll reports a BRT_INPUT_STATE when the revision changes,
 * so anything the app translated or measured itself must be done again. 0.3-5. */
int bread_app_translation_revision(BreadApp *,uint32_t *revision);
/* Speak TEXT now, interrupting other speech, from any screen while the app is in the foreground:
 * 1 spoken, 0 not now, -1 error. Use it for what a screen's own text does not say ("selected").
 * A surface's frame speech and the native widgets' speech are automatic. */
int bread_app_speak(BreadApp *,const char *text);
/* As bread_app_speak, but after what is being said (a row the user moved to) instead of
 * interrupting it; speech that interrupts still cuts it off. */
int bread_app_speak_after(BreadApp *,const char *text);
/* A firmware sound now (6 error, 8 invalid key, 21 boundary...; see bread_app_message), while the
 * app is in the foreground: 1 played, 0 not now, -1 error. */
int bread_app_feedback(BreadApp *,int feedback);
/* A braille cell (bit 0 dot 1 ... bit 7 dot 8) as text, in the computer braille table of the
 * device's language whatever grade the user reads (the z cell is "z", never "as"): the number of
 * code points written, or -1. */
int bread_app_backtranslate(BreadApp *,unsigned dots,uint32_t *,size_t);
/* COUNT cells (bit 0 dot 1 ... bit 7 dot 8; such as BRT_RAW_CELLS typing, value - 0x2800) as text,
 * translated together, with the table the firmware uses for the display, so the user's grade and
 * language apply (COMPUTER 0), or with computer braille (1). Returns the number of code points
 * written to TEXT, or -1 (bread_app_error; a CAPACITY too small names the size needed). 0 cells
 * give 0. Cells that only make sense with what follows (a capital or number sign, the first cell
 * of a contraction) should be translated with it. bread-app-runtime 0.3-5. */
int bread_app_backtranslate_cells(BreadApp *,const uint8_t *cells,size_t count,int computer,
 uint32_t *text,size_t capacity);
/* BRAILLE WITH POSITIONS (bread-app-runtime 0.3-6). bread_app_braille translates SIZE bytes of
 * UTF-8 TEXT (no NUL, at most 65536 bytes) as a frame's TEXT would be shown: with the table the
 * firmware uses for the display, or computer braille with BREAD_BRAILLE_COMPUTER. Text indices
 * count code points as the runtime decodes them, each control character (tab, line break) one,
 * shown as a space; they run from 0 to bread_app_braille_length, the end. CURSOR is a text index
 * (clamped to 0..length, so SIZE_MAX means the end); the cells do not depend on it. NULL on error
 * (bread_app_error), including a translator that names no table. It costs two translator calls
 * (one for empty text), each about 2 ms on the device (1.8 to 6 ms observed).
 * Free it with bread_app_braille_free, before bread_app_close. Each object is fixed: translate
 * again when the text changes, or when bread_app_translation_revision no longer equals
 * bread_app_braille_revision.
 *   cells        the cells (bit 0 dot 1 ... bit 7 dot 8), COUNT of them, owned by the object
 *   cursor_cell  bread_app_braille_cell_of(CURSOR), known without a further call
 *   grade        0 computer braille, 1 or 2, as the translator reports its table
 *   revision     the firmware's translation revision when it was translated
 *   exact        1: every position comes from the firmware's translator
 * bread_app_braille_cell_of: the first cell of text index INDEX (0..length; the end is COUNT), or
 * -1. Characters translated together (a contraction, a capital or number sign and its letter,
 * whitespace the translator collapses) share their group's first cell, so cell_of never decreases
 * with INDEX but may stay the same. With computer braille every position is known after
 * bread_app_braille; with grade 1 or 2 each new index costs one translator call, then is kept.
 * bread_app_braille_text_of: for CELL (0..COUNT), the first text index whose cell is at least CELL
 * (for COUNT, the first of any trailing characters that produce no cell, normally the end), or
 * -1. FIRST and LAST (may be NULL) get the text range of the group CELL belongs to, the characters
 * that produced it; for COUNT, the return value and the end. For the first cell of a group the
 * return value is FIRST; for a later cell of one (the letter after a capital sign) it is the
 * group after. Costs about 2*log2(length) calls with grade 1 or 2 the first time, fewer once
 * positions are known. Both fail with -1 for an index or cell out of range, and permanently for
 * the object (translate again) when the translator's answers disagree: cells that changed between
 * calls, or positions that are not monotone. */
typedef struct BreadBraille BreadBraille;
enum {BREAD_BRAILLE_COMPUTER=1};
BreadBraille *bread_app_braille(BreadApp *,const char *text,size_t size,unsigned flags,size_t cursor);
const uint8_t *bread_app_braille_cells(const BreadBraille *,size_t *count);
size_t bread_app_braille_length(const BreadBraille *);
size_t bread_app_braille_cursor_cell(const BreadBraille *);
int bread_app_braille_grade(const BreadBraille *);
uint32_t bread_app_braille_revision(const BreadBraille *);
int bread_app_braille_exact(const BreadBraille *);
long bread_app_braille_cell_of(BreadBraille *,size_t index);
long bread_app_braille_text_of(BreadBraille *,size_t cell,size_t *first,size_t *last);
void bread_app_braille_free(BreadBraille *);
/* An editor, per frame, with B for the line it shows:
 *   1. Translate the line with the text cursor: B = bread_app_braille(app, line, size, 0, cursor).
 *      When only the cursor moves, keep B and take bread_app_braille_cell_of(B, cursor) (one call
 *      the first time); translate again when the line changes or the revision does.
 *   2. Choose PAN so that the cursor's cell shows, for example cell / width * width.
 *   3. Copy cells[pan .. pan + width) into a width-byte DOTS array (0 past the end), OR dots 7-8
 *      over a selection's cells, from bread_app_braille_cell_of of its two edges, and present
 *      BreadAppFrame{.text = "", .dots = dots, .cursor = cursor_cell - pan, .cursor_visible = 1,
 *      .speech_text = ...}: with TEXT "" the display is exactly these cells, so it matches the map.
 *   4. A ROUTE input on cell VALUE: bread_app_braille_text_of(B, pan + VALUE, &first, &last) and
 *      put the cursor on FIRST (clamp pan + VALUE to COUNT first, past the end of the text).
 *   5. Pan edges: bread_app_braille_text_of(B, pan, ...) names the first character a window
 *      starting at PAN shows, and bread_app_braille_cell_of(B, first) the start of its group, to
 *      start a window on a whole group. */
int bread_app_home(BreadApp *);
/* Move focus to another running menu activity, such as a packaged application. */
int bread_app_focus(BreadApp *,int activity);
/* SCREENS (ABI 2). The app's UI is a stack. Screen 0 is the root (the surface, or a widget list
 * with BREAD_APP_WIDGETS), and the app pushes screens of native widgets and the firmware's
 * dialogs over it with ids of its choosing (unique among open screens). The top one shows from
 * the next bread_app_poll, with whatever was added to it in the same turn.
 * Exit (Space+E) closes the top screen, unless it was pushed with BREAD_SCREEN_MANUAL_BACK, in
 * which case the app gets BREAD_EVENT_BACK and decides (bread_app_pop), and the app stays in
 * front. Exit while a text field is being edited cancels the edit instead. A closed, answered or
 * dismissed screen is popped and reported; bread_app_pop closes a screen, and every screen above
 * it, without a report.
 * While a widget screen shows, a surface root is covered: bread_app_poll reports a state change
 * when it is uncovered, as for any focus change. */
/* From bread-app-runtime 0.4-2 screen ids 0xFFFFFF00 to 0xFFFFFFFE are the file picker's own: every call
 * that creates a screen refuses them with "reserved screen id". */
enum {BREAD_SCREEN_MANUAL_BACK=1};
int bread_app_push(BreadApp *,uint32_t screen,unsigned flags);
/* A surface screen: the app draws it with bread_app_present and gets its keys from bread_app_poll,
 * as on a surface root, while it is the top screen; it has no rows or widgets. FLAGS are
 * BrtSurfaceFlags (BRT_CAN_BACK, BRT_DISMISS_ANY, BRT_RAW_TERMINAL, BRT_EDITING; from
 * bread-app-runtime 0.3-5 also BRT_RAW_CELLS, BRT_EDIT_KEYS, BRT_RECOVER_OVERFLOW, which older
 * runtimes refuse with -1), fixed for the screen's life. Typing works as on the root (see
 * bread_app_poll). Exit closes it
 * (BREAD_EVENT_CLOSED) unless BRT_CAN_BACK makes Exit a BRT_COMMAND_BACK input for the app. A
 * state change (BRT_INPUT_STATE) from bread_app_poll means draw the top screen again. */
int bread_app_push_surface(BreadApp *,uint32_t screen,unsigned flags);
/* A message: one row of text, dismissed by any key but panning, or after TIMEOUT_MS (0: never).
 * FEEDBACK is a firmware sound played as it shows (0 none, 6 error beep, 8 invalid key, 21 boundary,
 * 22 default...; the NLS eReader's firmware plays none). */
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
/* The firmware's value dialog (see brt_create_value): one text field, then CONFIRM and CANCEL rows;
 * answered 1 or 0, then popped. FLAGS as for text fields. An answered value dialog, form or editor
 * stays readable (bread_app_value_text, its widgets' values, bread_app_editor_text) until the next
 * bread_app_poll after its event was read (bread_app_event; from 0.4-5 an event can arrive a poll
 * later, see there) or until the screen it returned to closes, whichever is first: popping that
 * screen, or that screen closing in the same poll, destroys it, and reading it then fails. */
int bread_app_value(BreadApp *,uint32_t screen,const char *label,const char *initial,const char *confirm,
 const char *cancel,unsigned flags);
int bread_app_value_text(BreadApp *,uint32_t screen,char *buffer,size_t size);
/* The firmware's form (see brt_create_form): add widgets to SCREEN (bread_app_add_text and the
 * others) and, from bread-app-runtime 0.4-6, action rows (bread_app_insert_row), then it shows
 * CONFIRM and CANCEL rows; answered 1 or 0, then popped. Enter on an action row is
 * BREAD_EVENT_ACTIVATED and the form stays open. */
int bread_app_form(BreadApp *,uint32_t screen,const char *title,const char *confirm,const char *cancel);
/* The firmware's full-screen text editor (see brt_create_editor): opens editing INITIAL; Exit
 * finishes and pops it. Read the text (as of when it was left) with bread_app_editor_text, as long
 * as a value dialog's answer stays readable (see bread_app_value). */
int bread_app_editor(BreadApp *,uint32_t screen,const char *label,const char *initial);
int bread_app_editor_text(BreadApp *,uint32_t screen,char *buffer,size_t size);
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
 *   FOCUSED    screen, row, value: the row (id) now focused on the display, and its index
 *   MENU       screen, row, value: the context-menu key (Space+M; Space+H on the NLS eReader;
 *              Ctrl+M on a QWERTY keyboard) on a list screen or a form (from runtime 0.3-7), with
 *              the focused row's id and index (0 and -1 on an empty screen, and on a form's
 *              confirm and cancel rows); answer it with a menu such as bread_app_ask_choice
 *   KEY        screen, row, value: a key the screen takes (bread_app_keys), with the focused
 *              row's id, and the key code as value
 *   SYSTEM     -, row, value: a system question's answer (bread_app_system): its id as row,
 *              value 1 (the first answer), 0 (the second) or -1 (refused)
 *   CHANGED    screen, value: a document's unsaved state, 1 changed / 0 clean, on each transition
 *              (typing, paste, bread_app_doc_set_changed); bread-app-runtime 0.4-1
 *   CURSOR     screen, value: a document's cursor (code points, saturating at INT32_MAX) after a
 *              key moved it; coalesced, the latest kept; 0.4-1
 *   FILE       screen, row: a file picker (BREAD_PICK_MANAGE) renamed (row BREAD_FILE_RENAMED) or
 *              deleted (BREAD_FILE_DELETED) a file or folder; bread_app_file_change names it
 *              (bread-app-runtime 0.4-2) */
enum BreadEventKind{BREAD_EVENT_ACTIVATED=1,BREAD_EVENT_BACK,BREAD_EVENT_CLOSED,BREAD_EVENT_ANSWERED,BREAD_EVENT_FOCUSED,
 BREAD_EVENT_MENU,BREAD_EVENT_KEY,BREAD_EVENT_SYSTEM,BREAD_EVENT_CHANGED=9,BREAD_EVENT_CURSOR=10,BREAD_EVENT_FILE=11};
typedef struct {enum BreadEventKind kind;uint32_t screen,row;int32_t value;} BreadEvent;
/* 1 an event, 0 none. Read them all after each poll. A cursor move (FOCUSED, or a document's CURSOR)
 * replaces the one of its kind still queued for the same screen. Past 64 queued, superseded cursor moves and then keys are dropped (and
 * logged); other events, and each screen's latest cursor position, are always kept.
 * From bread-app-runtime 0.4-5, events that came during a firmware callback are handed out once it
 * has finished (0 until then), when the firmware takes the app's speech and sounds again; the app
 * is woken then. */
int bread_app_event(BreadApp *,BreadEvent *);
/* ROWS AND WIDGETS of a list screen (the widget root, or one from bread_app_push); see the
 * matching brt_* calls in native_runtime.h. Live: they apply to a showing screen at once. */
int bread_app_rows(BreadApp *,uint32_t screen,const BrtRow *rows,size_t count);
int bread_app_label(BreadApp *,uint32_t screen,size_t row,const char *text);
int bread_app_insert_row(BreadApp *,uint32_t screen,size_t index,uint32_t id,const char *label);
int bread_app_remove_row(BreadApp *,uint32_t screen,size_t index);
int bread_app_move_row(BreadApp *,uint32_t screen,size_t from,size_t to);   /* runtime 0.3-7 */
int bread_app_cursor(BreadApp *,uint32_t screen,size_t row);
/* Whether Exit on the ROOT list goes back (app handles it, stays open) or leaves the app (default
 * on the top page). An app rendering its own pages on the root list sets this per page. */
int bread_app_can_back(BreadApp *,uint32_t screen,int can_back);
/* The keys SCREEN takes from the firmware, as key codes (see KEYS in native_runtime.h), each
 * arriving as BREAD_EVENT_KEY: listed keys before the firmware sees them; with
 * BRT_KEYS_UNHANDLED, also every key press the firmware leaves unhandled. */
int bread_app_keys(BreadApp *,uint32_t screen,const uint32_t *codes,size_t count,unsigned flags);
/* What CODE means in the firmware's keymap CONTEXT: 1 with its command name, 0 none, -1 error. */
int bread_app_key_command(BreadApp *,uint32_t code,const char *context,char *buffer,size_t size);
/* What INPUT, a COMMAND or RAW input from bread_app_poll, means in the firmware's keymap CONTEXT
 * ("EditPrompt", "Container", "Prompt"...), resolved from the event's own fields rather than a
 * synthesized press as bread_app_key_command does: 1 with the command name, 0 none, -1 error
 * (any other kind of input included). An editor can name its keys this way, for example a RAW
 * word move under BRT_EDITING|BRT_EDIT_KEYS|BRT_RAW_TERMINAL. bread-app-runtime 0.3-5. */
int bread_app_input_command(BreadApp *,const BrtInput *,const char *context,char *buffer,size_t size);
/* A system dialog from the firmware's notification centre, shown over whatever is current, also
 * while the app is in the background (see brt_system_dialog): KIND BRT_SYSTEM_MESSAGE or
 * BRT_SYSTEM_QUESTION. A question's answer is BREAD_EVENT_SYSTEM with its ID as row. */
int bread_app_system(BreadApp *,int kind,const BrtSystemDialog *,uint32_t *id);
/* The firmware's six-key (Perkins) entry on a QWERTY keyboard: 1 on, 0 off, as the stock braille
 * editor switches it. It applies to the whole device, so turn it off when the app loses focus
 * (the state change with focused == 0); the runtime turns it off when the app closes. */
int bread_app_perkins(BreadApp *,int on);
int bread_app_system_close(BreadApp *,uint32_t id);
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
/* A progress row (see brt_add_progress): FLAGS BRT_WAIT_PERCENT, BRT_WAIT_STEP; update it with
 * bread_app_update_progress (STEP may be NULL to leave the step unchanged). */
int bread_app_add_progress(BreadApp *,uint32_t screen,uint32_t id,const char *label,unsigned flags);
int bread_app_update_progress(BreadApp *,uint32_t screen,uint32_t id,unsigned done,unsigned total,const char *step);
int bread_app_set_status(BreadApp *,uint32_t screen,uint32_t id,const char *text,int announce);
/* A toast from the firmware's notification centre, shown over whatever is current, also while
 * the app is in the background (see brt_toast): FLAGS BRT_TOAST_FLUSH, BRT_TOAST_LOG. */
int bread_app_toast(BreadApp *,const char *text,int feedback,unsigned flags);
/* TEXT. The firmware translates any label that is one of its message ids into the device's
 * language (see TEXT AND TRANSLATION in native_runtime.h). These general-purpose ids exist in
 * Braille Reader 2.6 and NLS eReader 3.1, and each is shown with its English text. For example,
 * bread_app_ask(app, 5, "Delete this note?", BREAD_TEXT_DELETE, BREAD_TEXT_CANCEL, 0). Generated
 * by bread-uitest's scripts/message-ids.py sdk, which also lists all of a firmware's ids. */
/* Answers */
#define BREAD_TEXT_OK              "Mess_Confirm"          /* ok */
#define BREAD_TEXT_CANCEL          "Mess_Cancel"           /* cancel */
#define BREAD_TEXT_YES             "Mess_Yes"              /* yes */
#define BREAD_TEXT_NO              "Mess_No"               /* no */
#define BREAD_TEXT_ACCEPT          "Mess_Accept"           /* accept */
/* States */
#define BREAD_TEXT_ON              "Mess_On"               /* on */
#define BREAD_TEXT_OFF             "Mess_Off"              /* off */
#define BREAD_TEXT_ENABLED         "Mess_Enabled"          /* enabled */
#define BREAD_TEXT_DISABLED        "Mess_Disabled"         /* disabled */
#define BREAD_TEXT_SELECTED        "Mess_Selected"         /* selected */
#define BREAD_TEXT_DEFAULT         "Mess_Default"          /* default */
#define BREAD_TEXT_ALL             "Mess_All"              /* all */
#define BREAD_TEXT_NONE            "Mess_None"             /* none */
#define BREAD_TEXT_ALWAYS          "Mess_Always"           /* always */
#define BREAD_TEXT_NEVER           "Mess_Never"            /* never */
#define BREAD_TEXT_EMPTY           "Mess_Empty"            /* empty */
#define BREAD_TEXT_UNKNOWN         "Mess_Unknown"          /* unknown */
/* Actions */
#define BREAD_TEXT_SAVE            "Mess_Save"             /* save */
#define BREAD_TEXT_DELETE          "Mess_Delete"           /* delete */
#define BREAD_TEXT_CLOSE           "Mess_Close"            /* close */
#define BREAD_TEXT_OPEN            "Mess_Open"             /* open */
#define BREAD_TEXT_NEW             "Mess_New"              /* new */
#define BREAD_TEXT_RENAME          "Mess_Rename"           /* rename */
#define BREAD_TEXT_COPY            "Mess_Copy"             /* copy */
#define BREAD_TEXT_CUT             "Mess_Cut"              /* cut */
#define BREAD_TEXT_PASTE           "Mess_Paste"            /* paste */
#define BREAD_TEXT_SEARCH          "Mess_Search"           /* search */
#define BREAD_TEXT_DOWNLOAD        "Mess_Download"         /* download */
#define BREAD_TEXT_START           "Mess_Start"            /* start */
#define BREAD_TEXT_STOP            "Mess_Stop"             /* stop */
#define BREAD_TEXT_NEXT            "Mess_Next"             /* next */
#define BREAD_TEXT_PREVIOUS        "Mess_Previous"         /* previous */
#define BREAD_TEXT_BACK            "Mess_Back"             /* back */
#define BREAD_TEXT_MENU            "Mess_Menu"             /* menu */
/* Progress and results */
#define BREAD_TEXT_PLEASE_WAIT     "Mess_PleaseWait"       /* please wait */
#define BREAD_TEXT_LOADING         "Mess_Loading"          /* loading */
#define BREAD_TEXT_DOWNLOADING     "Mess_Downloading"      /* downloading */
#define BREAD_TEXT_COMPLETED       "Mess_Completed"        /* completed */
#define BREAD_TEXT_FAILED          "Mess_Failed"           /* failed */
#define BREAD_TEXT_ERROR           "Mess_Error"            /* error */
#define BREAD_TEXT_SAVED           "Mess_Saved"            /* saved */
#define BREAD_TEXT_DELETED         "Mess_Deleted"          /* deleted */
#define BREAD_TEXT_COPIED          "Mess_Copied"           /* copied */
#define BREAD_TEXT_CREATED         "Mess_Created"          /* created */
#define BREAD_TEXT_NO_RESULTS      "Mess_NoResults"        /* no results */
#define BREAD_TEXT_EMPTY_LIST      "Mess_EmptyList"        /* empty list */
#define BREAD_TEXT_FILE_NOT_FOUND  "Mess_FileNotFound"     /* file not found */
#define BREAD_TEXT_NOT_AVAILABLE   "Mess_NotAvailable"     /* not available */
#define BREAD_TEXT_NOT_SUPPORTED   "Mess_NotSupported"     /* Not supported */
#define BREAD_TEXT_ALREADY_EXISTS  "Mess_AlreadyExists"    /* already exists */
/* Fields */
#define BREAD_TEXT_NAME            "Mess_Name"             /* name */
#define BREAD_TEXT_TITLE           "Mess_Title"            /* title */
#define BREAD_TEXT_AUTHOR          "Mess_Author"           /* author */
#define BREAD_TEXT_DATE            "Mess_Date"             /* date */
#define BREAD_TEXT_TIME            "Mess_Time"             /* time */
#define BREAD_TEXT_SIZE            "Mess_Size"             /* size */
#define BREAD_TEXT_VERSION         "Mess_Version"          /* version */
#define BREAD_TEXT_VOLUME          "Mess_Volume"           /* volume */
#define BREAD_TEXT_PASSWORD        "Mess_Password"         /* password */
#define BREAD_TEXT_USERNAME        "Mess_Username"         /* username */
/* Reading */
#define BREAD_TEXT_TOP             "Mess_TopOfFile"        /* top */
#define BREAD_TEXT_BOTTOM          "Mess_EndOfFile"        /* bottom */
/* ID (a BREAD_TEXT_* or any firmware message id) as the firmware shows it (SPEECH 0) or speaks it
 * (SPEECH 1), in the device's language, like snprintf: see brt_translate. An unchanged result
 * means this firmware has no such id. */
int bread_app_translate(BreadApp *,const char *id,int speech,char *buffer,size_t size);
/* FILE HELPERS with the firmware's rules (bread-app-runtime 0.4-2).
 * bread_app_file_name: whether NAME (a file or folder name, no '/') is acceptable as the stock
 * editors judge it: BREAD_NAME_OK, BREAD_NAME_EMPTY (nothing but spaces), BREAD_NAME_INVALID_CHARACTER
 * (it holds one of the firmware's illegal characters, such as ? * : / \ | < > "), BREAD_NAME_INVALID
 * (a reserved name such as "con" or "LPT1.txt", only dots, or no name before the extension), or
 * -1. */
enum {BREAD_NAME_OK=0,BREAD_NAME_EMPTY=1,BREAD_NAME_INVALID_CHARACTER=2,BREAD_NAME_INVALID=3};
int bread_app_file_name(BreadApp *,const char *name);
/* The shared file manager sort order, BREAD_SORT_*: what the stock file manager and editors list files
 * by (folders always come first, by name). bread_app_set_file_sort changes it for every application
 * that shares it, as the stock "sort" does: 0, or -1. Braille Reader 2.6's editors share it; the NLS
 * eReader 3.1 file manager keeps its own order and neither reads nor writes it. */
enum {BREAD_SORT_NAME=0,BREAD_SORT_SIZE=1,BREAD_SORT_DATE=2,BREAD_SORT_TYPE=3};
int bread_app_file_sort(BreadApp *);
int bread_app_set_file_sort(BreadApp *,int order);
/* Storage medium INDEX: 0 is internal storage, then the media Baker has mounted (USB sticks, SD
 * cards), fetched afresh on each call. 1 with its root PATH (no trailing slash) and LABEL (a message
 * id such as "Mess_USB", shown as "usb", or the volume label of a medium of another type), 0 past
 * the last, -1 error. FLAGS (may be NULL) gets BREAD_PICKED_REMOVABLE and BREAD_PICKED_READ_ONLY. */
enum {BREAD_PICKED_EXISTS=1,BREAD_PICKED_OVERWRITE=2,BREAD_PICKED_REMOVABLE=4,BREAD_PICKED_READ_ONLY=8};
int bread_app_storage(BreadApp *,size_t index,char *path,size_t path_size,char *label,size_t label_size,unsigned *flags);
/* PATH as the stock editors show and speak it, like snprintf: the medium's label, then the path
 * below its root ("storage/documents/a.txt"), a folder with a trailing slash ("storage/documents/"),
 * a medium's root as its label alone ("usb"). A path on no medium comes back as it is. */
int bread_app_file_alias(BreadApp *,const char *path,char *buffer,size_t size);
/* FILE PICKER (bread-app-runtime 0.4-2). The stock text and braille editors' file screens, built
 * from the firmware's own rows, dialogs, choice lists and messages, pushed as SCREEN like any
 * other screen. It is answered once with BREAD_EVENT_ANSWERED (value 1 chosen, 0 cancelled), then
 * popped. The answer stays readable with bread_app_picked_path, bread_app_picked and
 * bread_app_picked_text until the next bread_app_poll, as a value dialog's does. The picker never
 * opens, reads or writes the chosen file: the application does. While it is open its own screens
 * report nothing to the application but its answer, and bread_app_pop(SCREEN) closes it without
 * one. One picker at a time; it needs room for 5 more screens on the stack.
 *   MODE  BREAD_PICK_OPEN    folders first, then the files FILTER admits, then "go to parent";
 *                            Enter on a folder opens it, on a file answers 1. Exit and "go to
 *                            parent" go up a level, from a medium's root to the storage list
 *                            (internal storage, then each USB stick or SD card), where Exit
 *                            answers 0.
 *         BREAD_PICK_FOLDER  folders only, "go to parent", then "select folder", which answers 1
 *                            with the folder shown.
 *         BREAD_PICK_SAVE    the stock Save As form: "filename" (a text field, editing when it
 *                            opens), "save", "cancel", "change path" (a FOLDER browser starting at
 *                            START) and the destination folder. Answers 1 with a path that is a
 *                            legal name, on writable storage, and either new or confirmed for
 *                            overwriting (BREAD_PICKED_EXISTS and BREAD_PICKED_OVERWRITE).
 *                            "cancel", or Exit, answers 0. The application writes the file and
 *                            shows "saved" (BREAD_TEXT_SAVED) itself.
 *   START     the folder to open in (NULL: the documents folder), absolute. Pass the folder of the
 *             file last opened or saved, as the stock editors do. A START that is on no storage
 *             medium, or no longer exists, opens the documents folder instead.
 *   SELECT    the name to put the cursor on in START (NULL: the first row).
 *   FOLDER    SAVE's destination (NULL: the documents folder). Pass where the application last
 *             browsed (an OPEN answer's BREAD_PICKED_FOLDER) to follow it, as the stock editors do.
 *   NAME      SAVE's initial name (NULL: empty). Pass the current name without its extension.
 *   EXTENSION SAVE: required, without the dot; appended unless the name already ends with it,
 *             ignoring case.
 *   FILTER    OPEN: NULL-terminated extensions without the dot, matched ignoring case; NULL admits
 *             every file. A name with no extension is hidden whenever FILTER is set. Names that
 *             start with "." or "~" are never shown.
 *   FLAGS     BREAD_PICK_MANAGE: the browser's context menu (the context-menu key), as the stock
 *             editors have it: info, rename, sort, where am i, select drive and delete, and their
 *             shortcut keys. A rename or delete is reported as BREAD_EVENT_FILE (below).
 *             BREAD_PICK_ENCODING: the menu also offers "select encoding" (the stock text editor's;
 *             the braille editor has none), the firmware's text encodings (Encodings::getEncodingsMap:
 *             "UTF-16", "UTF-8", "Windows-1252" on Braille Reader 2.6 in English) with the cursor
 *             on ENCODING; the choice, an encoding name, is reported with BREAD_PICKED_ENCODING,
 *             also when the picker is then cancelled. With BREAD_PICK_BRAILLE the firmware's
 *             braille file encodings instead (getBrfEncodingsMap: "ISO-8859-15", "UTF-8").
 *   ENCODING  with BREAD_PICK_ENCODING, the current encoding's name.
 * Folders are listed by name, files in the user's file manager sort order (bread_app_file_sort).
 * Set SIZE to sizeof(BreadPick); the fields this runtime does not know must be zero, and a size
 * smaller than this runtime's BreadPick is refused. -1 (bread_app_error) for an invalid request, a
 * picker already open, a full stack, or a reserved or duplicate id; otherwise 0 or 1 as
 * bread_app_push. */
enum {BREAD_PICK_OPEN=0,BREAD_PICK_FOLDER=1,BREAD_PICK_SAVE=2};
enum {BREAD_PICK_MANAGE=1,BREAD_PICK_ENCODING=2,BREAD_PICK_BRAILLE=4};
typedef struct {size_t size;unsigned mode,flags;const char *start,*select,*folder,*name,*extension;
 const char *const *filter;const char *encoding;} BreadPick;
int bread_app_pick_file(BreadApp *,uint32_t screen,const BreadPick *);
/* The answered path, absolute (a file for OPEN and SAVE, a folder for FOLDER; "" when cancelled),
 * like snprintf; -1 when SCREEN has no answer to read. */
int bread_app_picked_path(BreadApp *,uint32_t screen,char *buffer,size_t size);
/* The rest of the answer: FLAGS (BREAD_PICKED_EXISTS, and REMOVABLE and READ_ONLY for its medium),
 * SORT (the sort order it listed by), FILE_SIZE and MODIFIED (seconds since the epoch) of an
 * existing file. Set SIZE to sizeof(BreadPicked). 0, or -1. */
typedef struct {size_t size;unsigned flags;unsigned sort;int64_t file_size,modified;} BreadPicked;
int bread_app_picked(BreadApp *,uint32_t screen,BreadPicked *);
/* BREAD_PICKED_FOLDER: the folder the browser was left in, also when cancelled ("" at the storage
 * list), for the application to start the next picker in; BREAD_PICKED_NAME: the chosen name
 * (for SELECT next time); BREAD_PICKED_ENCODING: the encoding chosen in the menu, or else ENCODING
 * ("" without). Like snprintf; -1 as bread_app_picked_path. */
enum {BREAD_PICKED_FOLDER=1,BREAD_PICKED_NAME=2,BREAD_PICKED_ENCODING=3};
int bread_app_picked_text(BreadApp *,uint32_t screen,int what,char *buffer,size_t size);
/* The file or folder a picker renamed or deleted while open (BREAD_EVENT_FILE), until the next
 * bread_app_poll: its path FROM and, for a rename, its new path TO, like snprintf. Returns
 * BREAD_FILE_RENAMED or BREAD_FILE_DELETED, 0 when there is none, -1 on error. Follow a renamed
 * open document; mark a deleted one as having no file. */
enum {BREAD_FILE_RENAMED=1,BREAD_FILE_DELETED=2};
int bread_app_file_change(BreadApp *,uint32_t screen,char *from,size_t from_size,char *to,size_t to_size);
/* 0 closed; 1 native handlers still unwinding, poll and retry. While the app is focused it first
 * asks for the main menu and waits for the firmware to pause it.
 * SAVING STATE. The runtime installs no signal handlers: the process keeps the default actions
 * unless the app sets its own, and no SDK event announces a shutdown. Save at every
 * BRT_INPUT_STATE whose bread_app_state reports focused == 0 (the user left the app), and handle
 * SIGTERM and SIGINT in the app: set a flag in the handler, then save and loop bread_app_close
 * from the main loop. Do not call SDK functions from a signal handler. */
int bread_app_close(BreadApp *);
const char *bread_app_error(void);
/* DOCUMENT (bread-app-runtime 0.4-1). The firmware's document view (the stock text and braille
 * editors' own), full screen. The firmware's own keys work inside it: moves, selection, find and
 * replace, copy/cut/paste, routing, panning. Exit is always BREAD_EVENT_BACK, and the screen stays:
 * the app decides (ask to save, then bread_app_pop). The context-menu key is BREAD_EVENT_MENU, row 0
 * with the cursor as value; bread_app_keys applies. Older runtimes lack these calls, so an app that
 * uses them needs 0.4-1. On a firmware whose document is not characterized (NLS eReader 3.0.1)
 * bread_app_doc fails with "document unavailable for this firmware profile".
 * It edits UTF-8 text of any size the device holds (1 MB loads in about 1 s); the app loads and
 * saves files itself. Positions are code points, as bread_app_braille's. Every bread_app_doc_* call
 * is synchronous and may fail with "document busy" (also for a document pushed in the same turn,
 * until it is built); retry after the next bread_app_poll. Text calls take about 1 s per MB: push
 * bread_app_wait first for large files.
 * FLAGS:
 *   READ_ONLY       the user cannot change the text (the app still can); the read-mode key is held
 *   BRAILLE         six-dot braille editing (the braille editor's mode): text is U+2800..U+283F
 *                   cells and line breaks, shown untranslated (refuse typed dots 7 and 8 with
 *                   bread_app_doc_filter; six-key entry on QWERTY models is bread_app_perkins)
 *   COMPUTER        computer braille instead of the user's braille grade
 *   CONFIRM_DELETE  the firmware's delete confirmation (the stock "require confirmation")
 *   BRACKETS        the stock begin/end-of-text brackets */
enum {BREAD_DOC_READ_ONLY=1,BREAD_DOC_BRAILLE=2,BREAD_DOC_COMPUTER=4,BREAD_DOC_CONFIRM_DELETE=8,BREAD_DOC_BRACKETS=16};
int bread_app_doc(BreadApp *,uint32_t screen,unsigned flags);
/* Replace the whole text (SIZE bytes of UTF-8, no NUL), with the cursor at CURSOR and the display
 * starting at DISPLAY (SIZE_MAX: the cursor's line). Clears the changed state. */
int bread_app_doc_set_text(BreadApp *,uint32_t screen,const char *text,size_t size,size_t cursor,size_t display);
/* The whole text as a new NUL-terminated UTF-8 buffer (free() it), its byte length in *SIZE; NULL on
 * error. About 0.1 s per MB on the NLS eReader 3.1 emulator. */
char *bread_app_doc_text(BreadApp *,uint32_t screen,size_t *size);
typedef struct {size_t size;            /* sizeof(BreadDocState), set by the caller (append-only) */
 size_t length, cursor, selection_start, selection_end, display_start, display_end;
 int changed, read_only, crlf;          /* crlf: the text set had Windows line endings */
} BreadDocState;
int bread_app_doc_state(BreadApp *,uint32_t screen,BreadDocState *);
int bread_app_doc_set_cursor(BreadApp *,uint32_t screen,size_t cursor,size_t display); /* SIZE_MAX keeps */
int bread_app_doc_select(BreadApp *,uint32_t screen,size_t start,size_t end);  /* start==end: none */
/* Replace the selection (or insert at the cursor) with SIZE bytes of UTF-8; sets changed. */
int bread_app_doc_replace(BreadApp *,uint32_t screen,const char *text,size_t size);
int bread_app_doc_set_changed(BreadApp *,uint32_t screen,int changed);          /* after a save */
int bread_app_doc_set_flags(BreadApp *,uint32_t screen,unsigned flags,unsigned mask);
/* A firmware editing command, as the stock menus run them. FIND and REPLACE open the firmware's
 * dialog over the document, which must be showing. */
enum {BREAD_DOC_FIND=1,BREAD_DOC_FIND_NEXT,BREAD_DOC_FIND_PREVIOUS,BREAD_DOC_REPLACE,
 BREAD_DOC_COPY,BREAD_DOC_CUT,BREAD_DOC_PASTE,BREAD_DOC_SELECT_ALL,BREAD_DOC_MARK,
 BREAD_DOC_CANCEL_SELECTION,BREAD_DOC_INSERT_DATE,BREAD_DOC_INSERT_TIME};
int bread_app_doc_command(BreadApp *,uint32_t screen,int command);
/* BRF page layout: CELLS 10..42 per line, LINES 4..30 per page; 0, 0 turns it off. PAGINATE 1
 * shows the text paginated as it will be saved (the stock preview, and what to read for a BRF
 * save), 0 removes the pagination. */
int bread_app_doc_brf(BreadApp *,uint32_t screen,int cells,int lines);
int bread_app_doc_paginate(BreadApp *,uint32_t screen,int paginate);
/* Where the cursor is on the BRF page, as the firmware's "where am I" computes it: page, line on
 * the page and column on the line, from 1 (any pointer may be NULL). Only in a BRAILLE document
 * with a page layout (bread_app_doc_brf); otherwise -1, "no BRF page layout". */
int bread_app_doc_position(BreadApp *,uint32_t screen,int *page,int *line,int *column);
/* Bookmarks, the firmware's own: numbered 1..98, each at a position. The firmware keeps one list
 * for the app, which all its documents share; the document moves the positions as its text
 * changes, and removes a bookmark whose text is removed (with its own message). It does not keep
 * them for a file: to restore them, read them (bread_app_doc_bookmarks) and set them again
 * (bread_app_doc_set_bookmarks), for example when the file is opened again.
 * bread_app_doc_bookmark inserts NUMBER (0: the lowest free) at POSITION (SIZE_MAX: the start of
 * the word at the cursor, as the stock editors do) and returns its number; a number or position
 * already used is refused. bread_app_doc_bookmarks writes up to CAPACITY and returns the count. */
typedef struct {int number; size_t position;} BreadBookmark;
/* The document's key filter: a typed braille cell (U+2800 plus its dots) with any of DOTS (bit n-1
 * for dot n: 0xC0 is dots 7 and 8; 0 none) is not typed but arrives as BREAD_EVENT_KEY with the
 * cell as value. The app decides: refuse it with its own message, or type it itself
 * (bread_app_doc_replace). */
int bread_app_doc_filter(BreadApp *,uint32_t screen,unsigned dots);
int bread_app_doc_bookmark(BreadApp *,uint32_t screen,int number,size_t position);
int bread_app_doc_bookmark_go(BreadApp *,uint32_t screen,int number);
int bread_app_doc_bookmark_remove(BreadApp *,uint32_t screen,int number);
int bread_app_doc_bookmarks(BreadApp *,uint32_t screen,BreadBookmark *list,size_t capacity);
int bread_app_doc_set_bookmarks(BreadApp *,uint32_t screen,const BreadBookmark *list,size_t count);
/* DEVICE (bread-app-runtime 0.4-3): facts the firmware reports, for the app's own decisions.
 *   model     the EEPROM model id: 1 _APHBT20 (Chameleon 20), 2 _APHQT40 (Mantis Q40), 3 _HWBT20,
 *             4 _HWQT40, 5 _NLSBR20 (NLS eReader), 6 _HWBI40, 7 _HWBI20, 0x80 _DTBM, 0x81 _STREAMV3,
 *             0x82 _STRATUS2; 0 for a name not in this list
 *   name      the firmware's internal model name ("_APHQT40"), "" if it reports none
 *   language  the system language ("en_US", "da_DK"), "" if it reports none
 *   product, version  /etc/sw-versions' first line ("Braille_Reader", "2.6.0_build5120")
 * Set SIZE to sizeof(BreadDevice). 0, or -1. */
typedef struct {size_t size;int model;char name[16];char language[16];char product[32];char version[32];} BreadDevice;
int bread_app_device(BreadApp *,BreadDevice *);
/* ENCODINGS (bread-app-runtime 0.4-3): the encodings the firmware's own Encodings list offers for a
 * text file (BRF 0) or a BRF file (BRF 1), for the system language, as the file picker's select
 * encoding lists them, in the firmware's order (by value). VALUE is the firmware's name for the
 * encoding ("UTF-8", "Windows-1252", "octobraille"; the BRF list's default BRF encoding is "UTF-8"
 * and its "danish" is Windows-1252 text); LABEL is the firmware's message for it in the device's
 * language, or VALUE where the firmware has none. Returns the count (which may exceed CAPACITY;
 * call again with more), 0 where the firmware's list is unavailable, or -1. The strings stay valid
 * until the next call for the same list, or bread_app_close. */
typedef struct {const char *value,*label;} BreadEncoding;
int bread_app_encodings(BreadApp *,int brf,BreadEncoding *,size_t capacity);
#ifdef __cplusplus
}
#endif
#endif
