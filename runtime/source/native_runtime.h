#ifndef BREAD_NATIVE_RUNTIME_H
#define BREAD_NATIVE_RUNTIME_H
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
typedef struct BrtRuntime BrtRuntime;
struct pollfd;
typedef struct { uint32_t id; const char *label; } BrtRow;
/* surface_current: the current container is a surface (the root in surface mode, or one made by
 * brt_create_surface); current: its id, or BRT_NO_PARENT when it is not one of the app's. */
typedef struct { uint64_t generation; int focused; int root_current;
    unsigned native_depth, focus_transition; uint64_t focus_epoch;
    int surface_current; uint32_t current; } BrtState;
/* BRT_RAW_CELLS, BRT_EDIT_KEYS and BRT_RECOVER_OVERFLOW are opt-in additions (bread-app-runtime
 * 0.3-5); older runtimes refuse them with -1, so setting one also probes for it.
 *   BRT_RAW_CELLS         typed braille cells reach the app untranslated (see bread_app_poll in
 *                         app.h); the native layer delivers them as it always does.
 *   BRT_EDIT_KEYS         with BRT_EDITING: a key the EditPrompt keymap binds to anything but
 *                         BackSpace, DeleteChar, Tab, Enter, BrailleSpace or QwertySpace stays RAW
 *                         (so BRT_RAW_TERMINAL delivers it) instead of being resolved as a
 *                         Container, Prompt or BasicAction command. Ignored without BRT_EDITING.
 *   BRT_RECOVER_OVERFLOW  a full input queue (128 unread keys) is emptied and counted
 *                         (brt_lost) instead of failing every later poll. */
enum BrtSurfaceFlags { BRT_CAN_BACK=1, BRT_DISMISS_ANY=2, BRT_RAW_TERMINAL=4, BRT_EDITING=8,
    BRT_RAW_CELLS=16, BRT_EDIT_KEYS=32, BRT_RECOVER_OVERFLOW=64 };
typedef struct { unsigned flags; } BrtSurfaceOptions;
enum BrtInputKind { BRT_INPUT_COMMAND=1, BRT_INPUT_TEXT=2, BRT_INPUT_RAW=3, BRT_INPUT_STATE=4,
    BRT_INPUT_ROUTE=5 };
enum BrtCommand { BRT_COMMAND_NONE=0, BRT_COMMAND_PREVIOUS, BRT_COMMAND_NEXT,
    BRT_COMMAND_FIRST, BRT_COMMAND_LAST, BRT_COMMAND_SELECT, BRT_COMMAND_BACK,
    BRT_COMMAND_PAN_LEFT, BRT_COMMAND_PAN_RIGHT, BRT_COMMAND_DISMISS,
    BRT_COMMAND_BACKSPACE, BRT_COMMAND_DELETE, BRT_COMMAND_TAB };
typedef struct { enum BrtInputKind kind; enum BrtCommand command;
    unsigned char type, state, aux, source; uint32_t value; uint64_t generation,focus_epoch; } BrtInput;
/* A surface input, from the firmware's key event (five words: type, state, aux, value, source).
 *   TYPE    the event type: 1 a typed character, 2 a key combination; 0 for BRT_INPUT_STATE.
 *   STATE   the press state, 1 or 255. Releases, held keys and type 0 (duplicate) reports are
 *           never delivered.
 *   AUX, SOURCE  the low 8 bits of the event's words 2 and 4, as the firmware sent them. Their
 *           meaning (and which values a braille keyboard, the thumb keys or a QWERTY keyboard
 *           send) is not established; do not rely on them.
 *   VALUE   COMMAND and RAW: the key's code (see KEYS), even once a command is resolved, so
 *           brt_input_command / brt_key_command can name its binding in any keymap context.
 *           ROUTE: a zero-based physical cell index (0-126); the consumer checks it against its
 *           width and occupied cells. TEXT: a code point (the native layer gives a typed
 *           character as U+2800 plus its dots; the SDK's app.c translates it, see app.h).
 *   GENERATION  the runtime generation when the input was polled, not when it was pressed.
 *   FOCUS_EPOCH the focus epoch when the key was pressed.
 * Keys bound to the firmware's global commands (PlatformBaseApp, BaseApp, baker) are never
 * delivered. A combination is resolved in this order: Exit with BRT_CAN_BACK (an EditPrompt Exit
 * binding outranks Container's under BRT_EDITING); a routing key (ROUTE); with BRT_EDITING the
 * EditPrompt keys BackSpace, DeleteChar, Tab and Enter (BACKSPACE, DELETE, TAB, SELECT) and
 * BrailleSpace / QwertySpace (TEXT ' '); then Container PrevLine / NextLine / MoveFirst /
 * MoveLast (PREVIOUS, NEXT, FIRST, LAST), Prompt PanLeft / PanRight and BasicAction Enter
 * (SELECT), skipped under BRT_EDITING|BRT_EDIT_KEYS for a key EditPrompt binds otherwise; anything
 * else is RAW with BRT_RAW_TERMINAL, or left to the firmware. Which physical keys produce each
 * command depends on the device's keymap. A typed character is TEXT. With BRT_DISMISS_ANY, TEXT,
 * and a key that would be left to the firmware, arrive as DISMISS. */
/* Pure file inspection. It neither loads vendor code nor connects to D-Bus. */
const char *brt_probe(const char *library_directory);
/* Construction has native configuration/service side effects; never implicit. */
BrtRuntime *brt_open(const char *library_directory, const char *name, int activity);
int brt_claim_name(BrtRuntime *, const char *service_name);
/* Call public methods on the opening thread. Native keys run on a vendor worker;
 * focus callbacks run on the bus dispatcher. Snapshot locks never cover vendor
 * calls.
 * Updates (container creation, showing and destruction, rows and widgets) work before and
 * after start, including on what is showing. Each is validated when called, then applied in
 * call order on this thread whenever no native callback is in flight: 0 = applied now,
 * 1 = queued (brt_poll / brt_poll_event / brt_poll_input apply it), -1 = invalid or failed
 * (brt_error; a failure of a queued update is reported by the poll that applied it). A visible
 * change redraws the focused row; rows and containers removed are freed after a grace period,
 * since a vendor thread may still be finishing work on one. */
/* CONTAINERS, as the firmware has them. Container 0 is the root, created with the app; it is
 * current from brt_start unless another was shown first, and is never destroyed. The app
 * creates more with ids of its choosing, each optionally with a PARENT (another container, or
 * BRT_NO_PARENT), makes one current with brt_show_container, and destroys them when done.
 *   brt_create_container     a list of rows and widgets
 *   brt_create_message       showMessage's message dialog: one row of text that any key but
 *                            panning dismisses, or an optional timeout
 *   brt_create_question      the firmware's QuestionDialog: the question, a confirm row and a
 *                            cancel row
 *   brt_create_ask_choice    askChoice's dialog: rows that each answer and close it
 *   brt_create_document      DocumentReaderContainer: long read-only text to read through
 *   brt_create_wait          PleaseWaitContainer: a message, and progress, while the app works
 *   brt_create_value         EnterValueContainer: one text field to fill in, confirmed or cancelled
 *   brt_create_form          FormDialog: the app's widgets, then confirm and cancel rows
 *   brt_create_editor        MultilineEditPrompt full-screen: free multi-line text editing
 * The firmware's showMessage / ask / askChoice block until answered. These are the same dialogs
 * without blocking, and the answer arrives as an event. Dialogs and documents need a parent.
 *
 * Closing a container makes its parent current, as Container::close() does. The firmware itself
 * closes a container with a parent on Exit (Space+E), on its key thread, unless a text field in
 * it is being edited (Exit then cancels the edit). Answering or dismissing a dialog closes it the
 * same way, and the firmware puts the cursor back on the first row. Closing does not destroy the
 * container, so the app may show it again or destroy it. In a container without a parent, the
 * firmware leaves Exit to the app (BRT_EVENT_EXIT).
 *
 * A shown container becomes current at the next brt_poll / brt_poll_event / brt_poll_input, so
 * the rows and widgets added in the same turn are in place when it is first drawn and spoken. A
 * message's timeout starts, and a dialog's sound plays, when it is shown. Container ids, and row
 * and widget ids within a container, are the app's; destroying a container frees its id. */
/* TEXT AND TRANSLATION. The firmware looks up every label, message and question it shows or
 * speaks in its message catalog (gettext domain "br", in the device's language), as it does for
 * its own apps: text that is one of its message ids comes out translated ("Mess_Confirm" is "ok"
 * in English, "Mess_Cancel" "cancel"), and anything else as is. Its ids all look like
 * "Mess_EndOfFile", so ordinary text is not affected. Which ids exist depends on the firmware
 * version (the Bread SDK's app.h names general-purpose ones found on both as BREAD_TEXT_*);
 * brt_translate looks one up. */
#define BRT_NO_PARENT UINT32_MAX
/* NAME is the firmware's internal name for the container, seen only in its logs. The firmware
 * shows and speaks rows, never a container title. */
int brt_create_container(BrtRuntime *, uint32_t container, uint32_t parent, const char *name);
/* TIMEOUT_MS 0 = until a key. FEEDBACK is a firmware FeedbackType sound played when it is shown,
 * as the firmware's own messages do: 0 none, 6 error beep, 8 invalid key, 21 boundary, 22 default,
 * 23 chapter. The NLS eReader's firmware plays none. */
int brt_create_message(BrtRuntime *, uint32_t container, uint32_t parent, const char *text,
                       unsigned timeout_ms, int feedback);
/* Enter on the confirm row answers 1; Enter on the cancel row or Exit answers 0. The firmware's
 * own apps label the rows "Mess_Confirm" and "Mess_Cancel" (see TEXT AND TRANSLATION). */
int brt_create_question(BrtRuntime *, uint32_t container, uint32_t parent, const char *question,
                        const char *confirm, const char *cancel, int feedback);
/* ROWS are the choices (row id, label); the cursor starts on INITIAL < COUNT. */
int brt_create_ask_choice(BrtRuntime *, uint32_t container, uint32_t parent, const char *name,
                          const BrtRow *rows, size_t count, size_t initial);
/* The firmware's DocumentReaderContainer: TEXT to read through, read-only. Its lines are the
 * paragraphs (blank lines only separate them). The firmware's reading cursor moves through the
 * whole text with the device keymap's keys: by paragraph (also the Next / Previous thumb keys),
 * to the top or bottom, and by word or character where the keymap binds those (the NLS eReader's
 * does not). The paragraph at the cursor is spoken when it shows and after each paragraph move.
 * Exit closes it to its PARENT (required), reported as CLOSED. NAME is only a silent label. */
int brt_create_document(BrtRuntime *, uint32_t container, uint32_t parent, const char *name, const char *text);
/* Replace a document's text. Its setters take no lock, so this fails (when applied) while it is
 * showing. Set the text before showing it. */
int brt_set_document(BrtRuntime *, uint32_t container, const char *text);
/* The firmware's PleaseWaitContainer: MESSAGE in one row (a LoadingPrompt) with the firmware's
 * waiting animation (dots), spoken when shown and again from time to time and on Enter, while
 * the app works; the app closes it (brt_close_container) when done. Exit closes it to its PARENT
 * (required) too, reported as CLOSED, which the app may treat as cancelling the work. FLAGS:
 *   BRT_WAIT_PERCENT  the row starts with the percentage done ("30% Copying"), from
 *                     brt_set_progress (none done until then, which the firmware shows as 1%)
 *   BRT_WAIT_STEP     the row starts with the current step, from brt_set_step ("Book 2 Copying")
 * With both, the step comes first. */
enum BrtWaitFlags { BRT_WAIT_PERCENT = 1, BRT_WAIT_STEP = 2 };
int brt_create_wait(BrtRuntime *, uint32_t container, uint32_t parent, const char *message, unsigned flags);
/* Replace a wait screen's message (PleaseWaitContainer::setMessage); it is spoken. */
int brt_set_wait(BrtRuntime *, uint32_t container, const char *message);
/* DONE of TOTAL units of work (0 < TOTAL, DONE <= TOTAL), shown as a percentage with
 * BRT_WAIT_PERCENT (LoadingPrompt::setTotalWorkToDo / setTotalWorkDone). */
int brt_set_progress(BrtRuntime *, uint32_t container, unsigned done, unsigned total);
/* The current step, shown with BRT_WAIT_STEP (LoadingPrompt::setCurrentStepLabel). */
int brt_set_step(BrtRuntime *, uint32_t container, const char *text);
/* The firmware's EnterValueContainer: a text field labelled LABEL holding INITIAL, then a CONFIRM
 * row and a CANCEL row. It opens editing the field, with INITIAL selected (typing replaces it).
 * Confirming (Enter in the field, or the confirm row) answers 1; the cancel row or Exit (also
 * while editing) answers 0; either returns to its PARENT (required). FLAGS as for brt_add_text.
 * Its field is the device's own text input (EditPromptBuilder), so it is also typed with arrow
 * keys or multitap where the device has no braille keyboard. */
int brt_create_value(BrtRuntime *, uint32_t container, uint32_t parent, const char *label, const char *initial,
                     const char *confirm, const char *cancel, unsigned flags);
/* The text a value dialog was last confirmed with (INITIAL until then), into BUFFER (SIZE bytes,
 * NUL-terminated, truncated to fit); returns its full length, like snprintf. Cancelling puts the
 * field back to it. */
int brt_value_text(BrtRuntime *, uint32_t container, char *buffer, size_t size);
/* The firmware's full-screen text editor (MultilineEditPrompt): it opens editing INITIAL, with
 * LABEL as its heading, and the user types freely over several lines (Enter inserts a line break;
 * the editing keys move, select, find and replace within the text). It needs a PARENT: Exit
 * (Space+E) finishes, reading the text and closing to the parent, reported as CLOSED. The text is
 * the device's own input (braille, arrow keys or multitap), as for a text field. */
int brt_create_editor(BrtRuntime *, uint32_t container, uint32_t parent, const char *label, const char *initial);
/* The editor's text as of when it was last left (INITIAL before that), into BUFFER (SIZE bytes,
 * NUL-terminated, truncated to fit); returns its full length, like snprintf. */
int brt_editor_text(BrtRuntime *, uint32_t container, char *buffer, size_t size);
/* DOCUMENTS (bread-app-runtime 0.4-1). The firmware's document view (SpeakableDocument), as the
 * stock text and braille editors show it: full screen, the user edits its text with the
 * firmware's own keys (moves, selection, typing, find and replace, copy, cut and paste, routing,
 * panning). It needs a PARENT, and is never closed by the firmware: Exit (also from inside the
 * editor) is BRT_EVENT_EXIT, the context-menu key BRT_EVENT_MENU (row 0, the cursor as value), and
 * the app closes or destroys it. brt_set_keys applies to it. FLAGS are BrtDocFlags. Refused on a
 * firmware profile whose document is not characterized (NLS eReader 3.0.1).
 *   BRT_DOC_READ_ONLY       the user cannot change the text (Document::setReadMode); the app still
 *                           can, and the keymap's ReadingMode key, which would toggle it, is held
 *   BRT_DOC_BRAILLE         six-dot braille, as the stock braille editor edits: the text is cells
 *                           U+2800..U+283F and control characters (line breaks, form feeds), shown
 *                           untranslated (the app refuses typed dots 7 and 8 with brt_doc_filter,
 *                           and turns six-key entry on with brt_perkins, if it wants them)
 *   BRT_DOC_COMPUTER        computer braille instead of the user's braille grade
 *   BRT_DOC_CONFIRM_DELETE  the firmware's delete confirmation (the stock "require confirmation")
 *   BRT_DOC_BRACKETS        the stock begin and end of text brackets */
enum BrtDocFlags { BRT_DOC_READ_ONLY = 1, BRT_DOC_BRAILLE = 2, BRT_DOC_COMPUTER = 4, BRT_DOC_CONFIRM_DELETE = 8, BRT_DOC_BRACKETS = 16 };
int brt_create_doc(BrtRuntime *, uint32_t container, uint32_t parent, unsigned flags);
/* The brt_doc_* calls act at once (they are not queued), on the opening thread; a document
 * created in the same turn is built first, once no native callback is in flight, and until then
 * they fail with "document busy": retry after the next poll. The firmware's document takes no
 * locks, so each call also waits for a key being handled to finish, for at most 250 ms, and fails
 * with "document busy" after that; keys pressed during a call wait for it. Positions are code
 * points.
 * brt_doc_set_text replaces the whole text with SIZE bytes of UTF-8 (no NUL; refused unless valid),
 * with the cursor at CURSOR and the display from DISPLAY (SIZE_MAX: the cursor's line), both
 * clamped to the text; it clears the changed state. About 0.9 s per MB on the reader. */
int brt_doc_set_text(BrtRuntime *, uint32_t container, const char *text, size_t size, size_t cursor, size_t display);
/* The whole text as a new NUL-terminated UTF-8 buffer (free() it), its byte length in *SIZE (may be
 * NULL); NULL on error. About 0.1 s per MB (emulator). */
char *brt_doc_text(BrtRuntime *, uint32_t container, size_t *size);
/* A document's state. SIZE is set by the caller to the size of the struct it has (fields are only
 * ever appended; the call fills those that fit). LENGTH is the text's code points; the selection
 * is empty (both its ends the cursor) when there is none; the display shows DISPLAY_START up to
 * DISPLAY_END; CHANGED is the firmware's unsaved-document flag; READ_ONLY whether the user can
 * change the text; CRLF whether the text last set had Windows line endings (the firmware keeps
 * \n). */
typedef struct { size_t size;
    size_t length, cursor, selection_start, selection_end, display_start, display_end;
    int changed, read_only, crlf; } BrtDocState;
int brt_doc_state(BrtRuntime *, uint32_t container, BrtDocState *);
/* Put the cursor at CURSOR (clamped to the text; the selection goes) and the display at DISPLAY;
 * SIZE_MAX keeps either. */
int brt_doc_set_cursor(BrtRuntime *, uint32_t container, size_t cursor, size_t display);
/* Select START up to END (START <= END <= the length); START == END: no selection, the cursor
 * there. The cursor goes to END. */
int brt_doc_select(BrtRuntime *, uint32_t container, size_t start, size_t end);
/* Replace the selection (or insert at the cursor) with SIZE bytes of UTF-8, also in a read-only
 * document; the cursor is left at its start, and the changed state set. */
int brt_doc_replace(BrtRuntime *, uint32_t container, const char *text, size_t size);
/* Set or clear the changed state (after a save): BRT_EVENT_CHANGED reports it when it changes. */
int brt_doc_set_changed(BrtRuntime *, uint32_t container, int changed);
/* Set the BrtDocFlags in MASK to those in FLAGS. */
int brt_doc_set_flags(BrtRuntime *, uint32_t container, unsigned flags, unsigned mask);
/* A firmware editing command, as the stock editors' menus run them (Document::performFind and
 * the others): FIND and REPLACE open the firmware's dialog over the document, so it must be
 * showing; MARK starts or ends a selection at the cursor. */
enum BrtDocCommand { BRT_DOC_FIND = 1, BRT_DOC_FIND_NEXT, BRT_DOC_FIND_PREVIOUS, BRT_DOC_REPLACE, BRT_DOC_COPY,
    BRT_DOC_CUT, BRT_DOC_PASTE, BRT_DOC_SELECT_ALL, BRT_DOC_MARK, BRT_DOC_CANCEL_SELECTION, BRT_DOC_INSERT_DATE,
    BRT_DOC_INSERT_TIME };
int brt_doc_command(BrtRuntime *, uint32_t container, int command);
/* BRF page layout (EditPrompt::setBrfFormatting / setBrfFormatLimits): CELLS 10..42 per line and
 * LINES 4..30 per page, or 0, 0 for none. brt_doc_paginate 1 shows the text paginated as it will be
 * saved (EditPrompt::formatBrf: line breaks and form feeds added; read it then for a BRF save), 0
 * removes the pagination again (cancelFormatting). */
int brt_doc_brf(BrtRuntime *, uint32_t container, int cells, int lines);
int brt_doc_paginate(BrtRuntime *, uint32_t container, int paginate);
/* Where the cursor is on the BRF page, as the firmware's own "where am I" computes it
 * (EditableContent::whereAmI): *PAGE, *LINE on that page and *COLUMN on that line, each from 1 (any
 * may be NULL). Only in a six-dot document with a BRF page layout; otherwise -1 with "no BRF page
 * layout". */
int brt_doc_position(BrtRuntime *, uint32_t container, int *page, int *line, int *column);
/* Bookmarks, the firmware's own (its Bookmark class, as the stock editors use it): numbered 1..98,
 * each at a position (code points). The firmware keeps one list for the app's process, which its
 * documents share; the document moves the positions as its text changes, and removes a bookmark
 * whose text is removed (saying so with its own message). The firmware does not keep them for a
 * file: an app that wants them back reads them (brt_doc_bookmarks) and sets them again
 * (brt_doc_set_bookmarks).
 * brt_doc_bookmark inserts one numbered NUMBER (0: the lowest free) at POSITION (SIZE_MAX: the
 * start of the word at the cursor, as the stock editors place it) and returns its number;
 * refused if the number or the position already has one. brt_doc_bookmark_go puts the cursor at
 * one; brt_doc_bookmark_remove removes one. brt_doc_bookmarks writes up to CAPACITY of them, in
 * the firmware's order, and returns how many there are. brt_doc_set_bookmarks replaces them all
 * with COUNT given (numbers and positions unique, positions within the text). */
typedef struct { int number; size_t position; } BrtBookmark;
/* The document's key filter: a typed braille cell (U+2800 plus its dots) with any of DOTS (bit n-1
 * for dot n; 0 none) is not typed but reported as BRT_EVENT_KEY with the cell as value, for the app
 * to decide on: refuse it with its own message, or insert it (brt_doc_replace). The cell is only
 * reported on the key thread; the app's decision is on its own. brt_set_keys still takes other
 * keys by code. */
int brt_doc_filter(BrtRuntime *, uint32_t container, unsigned dots);
int brt_doc_bookmark(BrtRuntime *, uint32_t container, int number, size_t position);
int brt_doc_bookmark_go(BrtRuntime *, uint32_t container, int number);
int brt_doc_bookmark_remove(BrtRuntime *, uint32_t container, int number);
int brt_doc_bookmarks(BrtRuntime *, uint32_t container, BrtBookmark *, size_t capacity);
int brt_doc_set_bookmarks(BrtRuntime *, uint32_t container, const BrtBookmark *, size_t count);
/* The firmware's FormDialog: the widgets the app adds to it (brt_add_text, brt_add_toggle,
 * brt_add_choice, brt_add_status with its id, in order) and, from runtime 0.4-6, action rows
 * (brt_insert_row, at any index among them), then a CONFIRM row and a CANCEL row. Enter on an
 * action row reports it (ACTIVATED) and the form stays open, its fields as the user left them, so
 * the app can open something over it (a dialog, an editor) and come back. Shown with a text field first, it opens editing it. Committing a field reports it
 * and moves to the next, as in any list. From runtime 0.3-7 its widgets can be removed and moved
 * (brt_remove_row, brt_move_row) and the cursor put on its confirm and cancel rows (brt_set_cursor
 * with the number of widgets, and one more). The confirm row answers 1; the cancel row or Exit
 * answers 0; either returns to its PARENT (required). Cancelling does not undo values already
 * committed (each was reported as it was), so the app keeps what it needs to restore. TITLE is
 * only a silent name. */
int brt_create_form(BrtRuntime *, uint32_t container, uint32_t parent, const char *title, const char *confirm, const char *cancel);
int brt_show_container(BrtRuntime *, uint32_t container);
/* Close a container with a parent, as Container::close() does: if it is showing, its parent
 * becomes current. Nothing is reported (the app closed it); it can be shown again or destroyed. */
int brt_close_container(BrtRuntime *, uint32_t container);
/* Fails for the root and for a container with children (destroy those first). The container
 * that is showing can be destroyed once another has been shown (brt_show_container before it):
 * that one becomes current at once. Otherwise, applying it fails. */
int brt_destroy_container(BrtRuntime *, uint32_t container);
/* EVENTS (brt_poll_event):
 *   ACTIVATED  container, row: an action row, a toggle flip, a text-field commit, a choice change
 *   CLOSED     container, value BRT_CLOSED_BY_USER / BRT_CLOSED_BY_TIMEOUT: it closed to its parent
 *              by Exit, a dismissed message, or a message's timeout
 *   EXIT       container: Exit in a container without a parent (the firmware leaves it unhandled),
 *              or in a document (brt_create_doc)
 *   ANSWERED   container, row, value: an askChoice dialog's chosen row id and its index, or a
 *              question's, value dialog's or form's answer (1 confirm, 0 cancel or Exit; row 0);
 *              it has closed to its parent
 *   FOCUSED    container, row, value: the row (an action row's or widget's id) now focused on the
 *              display, and its display index; reported when the focused row changes, whether by
 *              the user (moving, first-letter navigation) or a container becoming current
 *              (Prompt::onFocus). Rows the firmware makes itself (a choice row's list, a
 *              question's rows) are not reported.
 *   MENU       container, row, value: the device's context-menu key in a list container or a form
 *              (Space+M; Space+H on the NLS eReader, where Space+M is the main menu; Ctrl+M on a
 *              QWERTY keyboard), with the focused row's id and display index (row 0 and -1 when
 *              it has no rows; on a form's confirm or cancel row, row 0 and -1); not while a text
 *              field is being edited. The firmware has no general
 *              context menu of its own (its apps each build theirs): answer it with a menu, such
 *              as brt_create_ask_choice. In a document: row 0, with the cursor as value
 *   KEY        container, row, value: a key the container takes (brt_set_keys), with the focused
 *              row's id (0 when none, or not a list), and the key's code as value
 *   SYSTEM     BRT_NO_PARENT, row, value: a system question's answer (brt_system_dialog), its id
 *              as row, value 1, 0 or -1 (refused)
 *   CHANGED    container, value: a document's unsaved state, 1 changed or 0 clean, on each change
 *              (typing, paste, brt_doc_set_changed; not brt_doc_set_text, which clears it)
 *   CURSOR     container, value: a document's cursor (code points, saturated at INT32_MAX) after a
 *              key moved it; one queued per document, the latest
 * brt_poll returns only ACTIVATED rows and discards the other kinds; use one or the other. */
enum BrtEventKind { BRT_EVENT_ACTIVATED = 1, BRT_EVENT_CLOSED, BRT_EVENT_EXIT, BRT_EVENT_ANSWERED,
    BRT_EVENT_FOCUSED, BRT_EVENT_MENU, BRT_EVENT_KEY, BRT_EVENT_SYSTEM, BRT_EVENT_CHANGED, BRT_EVENT_CURSOR };
enum BrtCloseReason { BRT_CLOSED_BY_USER = 0, BRT_CLOSED_BY_TIMEOUT = 1 };
typedef struct { enum BrtEventKind kind; uint32_t container; uint32_t row; int32_t value; } BrtEvent;
int brt_poll_event(BrtRuntime *, int milliseconds, BrtEvent *);
/* POLLING. brt_poll_event, brt_poll_input and brt_poll make a pass (the app's bus, queued updates,
 * timeouts, system dialog answers) and return what it found; finding nothing, they wait up to
 * MILLISECONDS for something to happen (a key, an event, a firmware callback finishing, a bus
 * message, a timeout due) and make one more pass. MILLISECONDS -1 waits until something happens;
 * 0 never waits. brt_poll_input also stops waiting when an event is queued, for the caller to take.
 * (Before runtime 0.3-7 they slept the whole time, at most 1000 ms, and -1 was invalid.)
 *
 * An app with descriptors of its own waits on brt_poll_fds's with them instead: it fills at most
 * CAP (3 is enough) and gives the time until the runtime next has work due in TIMEOUT_MS (-1:
 * none, 0: something to take now), and the app then polls with 0. Returns how many it filled, -1
 * on error. */
int brt_poll_fds(BrtRuntime *, struct pollfd *fds, size_t cap, int *timeout_ms);
/* A TOAST is shown by the firmware's notification centre (com.humanware.app.notification, the
 * service that BaseApp::displayToast calls over D-Bus) over whatever is current, this app's
 * screens or another app's, so it works while the app is in the background too. It shows for the
 * user's toast display time (a System Settings setting; the centre takes no time from the app),
 * or until the user dismisses it. FEEDBACK is a FeedbackType sound (see brt_create_message).
 * The flags are the service's own: BRT_TOAST_FLUSH sets flushAppQueue (this app's notifications
 * still queued there are dropped), BRT_TOAST_LOG sets logged. Applied at once (not queued). */
enum BrtToastFlags { BRT_TOAST_FLUSH = 1, BRT_TOAST_LOG = 2 };
int brt_toast(BrtRuntime *, const char *text, int feedback, unsigned flags);
/* Six-key (Perkins) entry on a QWERTY keyboard: ON 1 turns the firmware's Perkins emulation on
 * (the activity manager's forcePerkinsEmulation, as the stock braille editor uses it), 0 off. It
 * applies to the whole device until turned off; the runtime turns it off when it closes. The app
 * should turn it off when it loses focus. */
int brt_perkins(BrtRuntime *, int on);
/* ID (a firmware message id, see TEXT AND TRANSLATION) as the firmware shows it in braille
 * (SPEECH 0) or speaks it (SPEECH 1: a few ids have spoken wording, "U S B" for "usb"), in the
 * device's language, into BUFFER (SIZE bytes, NUL-terminated, truncated to fit). Returns the
 * text's full length in bytes, like snprintf. Text that is not a message id on this firmware
 * comes back unchanged, so an unchanged result means the id is not available. */
int brt_translate(BrtRuntime *, const char *id, int speech, char *buffer, size_t size);
/* ROWS AND WIDGETS of a list container (the root, or one from brt_create_container) or, widgets
 * appended, and action rows inserted one at a time (0.4-6), of a form (brt_create_form). Rows are
 * addressed by display index: action rows and widgets together, in the order shown. */
/* Replace every row; toggles, text fields and choices are removed too. The cursor keeps its
 * position, clamped. */
int brt_set_rows(BrtRuntime *, uint32_t container, const BrtRow *, size_t);
/* Relabel the action row at display index ROW. */
int brt_set_label(BrtRuntime *, uint32_t container, size_t row, const char *);
/* Insert an action row at display INDEX (0 to the number of rows) or remove the row (an action
 * row or a widget) at INDEX: Container::addPrompt(prompt, index) / removePrompt. The cursor stays
 * on the row it was on (the firmware would leave its index unchanged, silently moving it to
 * another row); removing the focused row shows the row the cursor lands on. */
int brt_insert_row(BrtRuntime *, uint32_t container, size_t index, uint32_t id, const char *label);
int brt_remove_row(BrtRuntime *, uint32_t container, size_t index);
/* Move the row (an action row or a widget) at display index FROM to TO, with the cursor staying
 * on the row it was on, on a list or a form (runtime 0.3-7; from then, a form's widgets can be
 * removed too). */
int brt_move_row(BrtRuntime *, uint32_t container, size_t from, size_t to);
/* Append a native ToggleValuePrompt row after the existing rows (a fresh brt_set_rows clears it
 * too); widget ids must be unique within the container. on_label/off_label are the
 * value text for the two states; initial != 0 starts in the first (on) state. Activating the
 * row (Enter) flips the state, refreshes the native display, and reports the row id like an
 * action row; read the new state with brt_toggle_state. Returns -1 and sets brt_error on a
 * firmware profile whose ToggleValuePrompt ABI is not yet characterized. */
int brt_add_toggle(BrtRuntime *, uint32_t container, uint32_t id, const char *label,
                   const char *on_label, const char *off_label, int initial);
/* Set a toggle row's state from the application (1 = first/on). Not reported. */
int brt_set_toggle(BrtRuntime *, uint32_t container, uint32_t id, int state);
/* A text field is a native EditPrompt row, "label: value", appended like a toggle. Enter starts
 * editing (typing goes straight to the firmware's editor); Enter again commits, leaves edit
 * mode, reports the row id and moves to the next row (the firmware's form behavior); Exit while
 * editing cancels and restores the last committed value. Moving off the field while editing
 * keeps what was typed as its value, without reporting it. It is built by the firmware's
 * EditPromptBuilder, so it is the device's own text input: typed on a braille or QWERTY
 * keyboard, or entered with arrow-key character wheels or multitap on a device without one. */
enum BrtTextFlags {
    BRT_TEXT_SILENT = 1,  /* no speech echo of typing or the value (braille still shows it) */
    BRT_TEXT_NUMERIC = 2, /* the firmware refuses to commit anything but digits 0-9 */
    /* At most one: while the field is edited the firmware forces this braille grade, and says so
     * (ForcedBrailleEditPrompt), e.g. computer braille for a password or an address. */
    BRT_TEXT_COMPUTER_BRAILLE = 4, BRT_TEXT_UNCONTRACTED = 8, BRT_TEXT_CONTRACTED = 16
};
int brt_add_text(BrtRuntime *, uint32_t container, uint32_t id, const char *label, const char *initial,
                 unsigned flags);
/* A multi-line text field (the firmware's MultilineEditPrompt), for notes and longer text: like
 * brt_add_text, but while editing Enter inserts a line break, so the value may span lines. */
int brt_add_multiline(BrtRuntime *, uint32_t container, uint32_t id, const char *label, const char *initial);
/* Replace the value. While the user is editing the field, it replaces what they are editing if
 * they have typed nothing yet; otherwise it becomes the committed value (Exit puts it back, Enter
 * commits what they typed). Before runtime 0.3-7 it failed (through the poll if queued) while the
 * field was being edited. */
int brt_set_text(BrtRuntime *, uint32_t container, uint32_t id, const char *value);
/* The last committed value (UTF-8): copies up to SIZE-1 bytes and a NUL into BUFFER (which may
 * be NULL when SIZE is 0) and returns the full length, or -1. Typing in the field still being
 * edited is not seen; typing the user moved off the field with is. */
int brt_text_value(BrtRuntime *, uint32_t container, uint32_t id, char *buffer, size_t size);
/* A choice row is a native MultipleValuePrompt, "label: option". Enter opens the firmware's list
 * of the COUNT options with the current one focused; choosing one closes it and reports the
 * row id (Exit closes it unchanged). INITIAL < COUNT. */
int brt_add_choice(BrtRuntime *, uint32_t container, uint32_t id, const char *label,
                   const char *const *options, size_t count, size_t initial);
/* Select option INDEX from the application. Not reported. */
int brt_set_choice(BrtRuntime *, uint32_t container, uint32_t id, size_t index);
/* The selected option index, or -1. Reflects applied updates only. */
int brt_choice_value(BrtRuntime *, uint32_t container, uint32_t id);
/* A status row is a native Prompt that shows and speaks TEXT and does nothing on Enter, for live
 * status (progress, counts, state). Ids share the widget id space. BRT_STATUS_DIFF uses the
 * firmware's DiffPrompt (3.1 only; refused elsewhere): an update speaks and shows only the part
 * from the first changed word on ("46%" after "Downloading 45%"); focusing the row again speaks
 * it whole. Speaking only the changed part starts once the full text, spoken when the row was
 * shown, has finished playing. */
enum BrtStatusFlags { BRT_STATUS_DIFF = 1 };
/* A progress row (the firmware's LoadingPrompt) in a list, for a background task: LABEL with, by
 * FLAGS (BRT_WAIT_PERCENT, BRT_WAIT_STEP as for brt_create_wait), a percentage and current step.
 * Update it with brt_update_progress; it does not take Enter. */
int brt_add_progress(BrtRuntime *, uint32_t container, uint32_t id, const char *label, unsigned flags);
int brt_update_progress(BrtRuntime *, uint32_t container, uint32_t id, unsigned done, unsigned total, const char *step);
int brt_add_status(BrtRuntime *, uint32_t container, uint32_t id, const char *text, unsigned flags);
/* ANNOUNCE != 0: if the row is focused it redraws and speaks the new text now (every time: the
 * firmware's 5 s limit on re-speaking a row is reset first). 0: a focused row redraws silently. */
int brt_set_status(BrtRuntime *, uint32_t container, uint32_t id, const char *text, int announce);
/* Put the cursor on row INDEX (0-based in display order: the action rows, then appended
 * widgets in the order added). When the container is showing, the row is shown and announced. */
int brt_set_cursor(BrtRuntime *, uint32_t container, size_t index);
/* SYSTEM DIALOGS, from the firmware's notification centre (com.humanware.app.notification), as
 * the firmware's own services show them: over whatever is current, this app's screens or another
 * app's, so they work while the app is in the background too. KIND:
 *   BRT_SYSTEM_MESSAGE    TEXT, which takes the user's keys until dismissed (a routing key),
 *                         unlike a toast; no answer
 *   BRT_SYSTEM_QUESTION   TEXT with two answers: the firmware's own, or OPTION1 (answers 1) and
 *                         OPTION2 (answers 0); with TITLE and EXTRA, a row named TITLE that
 *                         opens EXTRA, to read and close, comes before them
 * (The centre's confirmation dialog, confirmed by a pound or Play key it names only in speech,
 * and its text input, which braille typing does not reach, are for other HumanWare devices.)
 * FEEDBACK is a sound (see brt_create_message). PRIORITY is the centre's: 1, as the firmware's
 * apps pass, goes ahead of the notifications waiting there at 0 (toasts are 0), behind those
 * already at 1; 0 waits in turn. Its 2 is refused: the power manager's fatal level, whose
 * question, answered with its first option, keeps the centre in focus for good. FLAGS: BRT_SYSTEM_FLUSH drops this app's dialogs
 * and toasts still queued there; BRT_SYSTEM_LOG keeps it in the centre's log; BRT_SYSTEM_FORCED
 * is a question's "forced". Texts may be firmware message ids, shown in the device's language.
 * 1 with the dialog's id (the runtime's) in UID, or -1. Sent at once; nothing waits on the centre.
 * A question's answer arrives as BRT_EVENT_SYSTEM (container BRT_NO_PARENT, row the id, value 1
 * the first answer, 0 the second, -1 the centre refused it). The centre names the app, not the
 * dialog, in its answers: they are matched to questions in the order asked, as the centre shows
 * them in turn. brt_system_close closes the one showing, which answers it 0; on 3.1 one still
 * waiting behind another dialog is not taken away, and shows in its turn. */
enum BrtSystemKind { BRT_SYSTEM_MESSAGE = 1, BRT_SYSTEM_QUESTION };
enum BrtSystemFlags { BRT_SYSTEM_FLUSH = 1, BRT_SYSTEM_LOG = 2, BRT_SYSTEM_FORCED = 4 };
typedef struct { const char *text, *option1, *option2, *title, *extra; int feedback, priority; unsigned flags; } BrtSystemDialog;
int brt_system_dialog(BrtRuntime *, int kind, const BrtSystemDialog *, uint32_t *uid);
int brt_system_close(BrtRuntime *, uint32_t uid);
/* KEYS, as the firmware gives them: the code of a KeyCombinationEvent. A typed braille character is
 * U+2800 plus its dots (bit n-1 for dot n; 0x10000 may be set as well). A combination with Space is
 * 0xF800 plus its dots: Backspace is dot 7 (0x40) and Enter dot 8 (0x80), together or alone, so
 * Space+Enter+T is 0xF89E. Without Space, in computer braille, Backspace or Enter with dots is a
 * typed character; in contracted braille it is the same combination, and on the NLS eReader it
 * also has bit 25 (0x2000000, the firmware's "fake space"). Thumb keys are bits 20 to 23
 * (Previous 0x100000, Back 0x200000, Advance 0x400000, Next 0x800000).
 *
 * brt_set_keys sets the keys CONTAINER takes from the firmware, replacing what it took before. A
 * key press whose code is in CODES goes to the app before the firmware sees it, even one the
 * firmware binds (the app chooses); with BRT_KEYS_UNHANDLED, every other key press that
 * nothing in the firmware handles (no command of the container's, not Exit, none of the
 * firmware's global commands) goes to the app too, instead of the firmware's invalid-key sound.
 * Each arrives as BRT_EVENT_KEY. Not while a text field is being edited (its keys are typing).
 * It applies to lists, forms, dialogs, documents (brt_create_document and brt_create_doc) and wait
 * screens, and not to surfaces (brt_poll_input), editors or value dialogs.
 * brt_key_command looks up what CODE means in the firmware's keymap CONTEXT ("Container",
 * "BasicAction", "EditPrompt", "BaseBookshelf", "PlatformBaseApp", "BaseApp", "baker"...): 1 with
 * the command's name in OUT, 0 none, -1 error. */
enum BrtKeyFlags { BRT_KEYS_UNHANDLED = 1 };
int brt_set_keys(BrtRuntime *, uint32_t container, const uint32_t *codes, size_t count, unsigned flags);
int brt_key_command(BrtRuntime *, uint32_t code, const char *context, char *out, size_t size);
/* As brt_key_command, for a COMMAND or RAW input from brt_poll_input, rebuilt from its own TYPE,
 * STATE, AUX, VALUE and SOURCE rather than a synthesized press (brt_key_command sends aux 0 and
 * source 1). -1 for any other kind of input. */
int brt_input_command(BrtRuntime *, const BrtInput *, const char *context, char *out, size_t size);
/* A root (parentless) list that handles Exit itself (BRT_EVENT_EXIT, app stays) vs lets the app close. */
int brt_set_can_back(BrtRuntime *, uint32_t container, int can_back);
/* Current state of a toggle row by id: 1 = first/on, 0 = second/off, -1 unknown/error.
 * Reflects applied updates only. */
int brt_toggle_state(BrtRuntime *, uint32_t container, uint32_t id);
int brt_state(BrtRuntime *, BrtState *);
/* Baker's launch argument, as the firmware's own ArgumentParser split it
 * (key=value items, quotes stripped). It belongs to the focus_epoch at the end
 * of the resume that delivered it when one of the app's containers is current
 * (the root or one it made, such as a list, dialog or surface) or, if a firmware
 * container that is not the app's was current then, to the epoch when the app's
 * containers are current again. Any later refocus (returning to the root, a
 * native dialog returning) has no argument. 1 copies the NUL-terminated value;
 * 0 the current epoch has no such key, or the app is not focused; -1 invalid
 * request or capacity below value length + 1. */
int brt_focus_argument(BrtRuntime *, const char *key, char *value, size_t capacity);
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
/* Display serials: brt_surface_write counts the frames it writes (the first is 1). FRAME is the
 * count now (0 before any). brt_input_frame gives the count when the key that brt_poll_input last
 * returned was pressed (0 before any input). 0, or -1. */
int brt_frame_serial(BrtRuntime *, uint64_t *frame);
int brt_input_frame(BrtRuntime *, uint64_t *frame);
/* Inputs lost since the runtime was created: surface keys discarded unread (a focus, screen or
 * surface change, a key classified while one happened, a full queue) and widget events dropped
 * from a full event queue. OVERFLOWS (may be NULL) counts full surface queues recovered under
 * BRT_RECOVER_OVERFLOW. Both only grow. 0, or -1. */
int brt_lost(BrtRuntime *, uint64_t *lost, uint64_t *overflows);
int brt_speak(BrtRuntime *, uint64_t lease, const char *text);
/* Speak TEXT now, interrupting the firmware's speech, while any of the app's containers is current
 * in the foreground (not only a surface): 1 spoken, 0 not now (in the background, during a
 * transition or a native callback), -1 error. Silent on a model without text-to-speech. */
int brt_say(BrtRuntime *, const char *text);
/* As brt_say, but after what the firmware is saying rather than interrupting it (the audio
 * server's queue), as the firmware speaks a row's hint after its label. Speech that interrupts
 * (a row the user moves to, brt_say) still cuts it off. */
int brt_say_after(BrtRuntime *, const char *text);
/* A firmware FeedbackType sound now (6 error, 8 invalid key, 21 boundary; see brt_create_message),
 * as dialogs play them, while any of the app's containers is current in the foreground: 1 played,
 * 0 not now, -1 error. 0 plays nothing. */
int brt_feedback(BrtRuntime *, int feedback);
/* A surface pushed over PARENT (see brt_set_surface) is an empty Container whose keys arrive from
 * brt_poll_input and whose display brt_surface_write draws while it is current, as for the root in
 * surface mode. FLAGS are BrtSurfaceFlags. Exit closes it to PARENT (reported CLOSED) unless
 * BRT_CAN_BACK makes Exit a BRT_COMMAND_BACK input; it holds no rows or widgets. */
int brt_create_surface(BrtRuntime *, uint32_t id, uint32_t parent, unsigned flags);
int brt_home(BrtRuntime *);
int brt_focus(BrtRuntime *, int activity);
int brt_poll(BrtRuntime *, int milliseconds, uint32_t *activated_row);
void brt_close(BrtRuntime *);
/* 0 destroyed, 1 close deferred until in-flight native callbacks unwind, -1 error.
 * A deferred runtime may still pump native focus ACKs; app events are suppressed. */
int brt_try_close(BrtRuntime *);
const char *brt_error(void);
/* FILE HELPERS, internal to the SDK's file picker (picker.c): the firmware's own rules and
 * services, each -1 when this firmware lacks them (the picker then uses its built-in ones).
 * brt_file_name_check: NAME as fileUtil::removeIllegalChars and fileUtil::isLegalFileName judge it,
 * with Keypad's ExcludedCharacters defaults unless the firmware's ExcludedCharacters.xml loads:
 * 0 acceptable, 1 empty (blank), 2 an illegal character, 3 an illegal name. */
int brt_file_name_check(BrtRuntime *, const char *name);
/* The storage media Baker has mounted: its getDevices XML (com.humanware.service.baker, /Hardware,
 * hwcommon.hardware), like snprintf. Internal storage is never in it. */
int brt_file_devices(BrtRuntime *, char *xml, size_t size);
/* 1 if Baker signalled a medium coming or going (deviceDetect) since the last call, else 0. The
 * first call starts watching. */
int brt_file_devices_changed(BrtRuntime *);
/* As brt_translate (braille), the plural form for N of an id whose catalog entry has one. */
int brt_translate_plural(BrtRuntime *, const char *id, unsigned long n, char *buffer, size_t size);
/* T (seconds since the epoch) in the user's date and time formats (the firmware's TimeManager), like snprintf. */
int brt_file_date_time(BrtRuntime *, int64_t t, char *buffer, size_t size);
/* The firmware's text encodings (Encodings::getEncodingsMap), or with BRAILLE its braille ones
 * (getBrfEncodingsMap), in the stock editors' order: entry INDEX's message id in ID and encoding
 * name in NAME (each cut to its size), 1; 0 past the last; -1 unavailable. */
int brt_file_encodings(BrtRuntime *, int braille, size_t index, char *id, size_t id_size, char *name, size_t name_size);
/* Put the cursor on text field ID of a list CONTAINER and start editing it, as a form does with its
 * first field: now if CONTAINER is showing, else when it is next shown. */
int brt_edit_field(BrtRuntime *, uint32_t container, uint32_t id);
/* DEVICE FACTS (bread-app-runtime 0.4-3): the firmware's system language ("en_US", "da_DK";
 * PlatformBaseApp::getSysLang) and internal model name ("_APHQT40", "_NLSBR20";
 * getModelNameInternal), like snprintf; -1 when this firmware lacks them. */
int brt_system_language(BrtRuntime *, char *buffer, size_t size);
int brt_model_name(BrtRuntime *, char *buffer, size_t size);
#ifdef __cplusplus
}
#endif
#endif
