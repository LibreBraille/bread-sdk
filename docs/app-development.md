# Developing applications

Native applications run on the reader alongside the stock ones. They show text
on the braille display, take keys from the reader's keyboard, appear in the main
menu, and can open files from the file manager.
[Package Manager](https://github.com/LibreBraille/package-manager)
is a complete example built from the reader's own widgets, and
[Braille Shell](https://github.com/LibreBraille/braille-shell)
is a complete example that draws its own display.

An application needs:

1. a program linked against the [native runtime](../runtime/)
   (`libbread-app.so`);
2. a registry file that gives it a menu entry;
3. an Entware package that installs both.

The runtime supports commercial Braille Reader 2.6.0 build 5120 and NLS eReader
3.0.1 and 3.1.0. On other firmware, opening the runtime fails, so the
application cannot start.

## The runtime

Include [`app.h`](../runtime/source/app.h) and link with
`-lbread-app`. The library is installed by the `bread-app-runtime` package in
`/opt/lib/bread-app-runtime`. Every call must come from the thread that opened
the application.

The smallest application draws its own line of text on the display (a
*surface*), which suits a terminal or a game. Most applications are better built
from the reader's widgets; see [Widgets and screens](#widgets-and-screens).

```c
#include "app.h"

int main(void) {
    if (bread_app_abi_version() != BREAD_APP_ABI_VERSION) return 3;
    int cells = bread_app_cells();                 /* 20 or 40 */
    BreadAppOptions options = {"notes", "com.humanware.app.notes", 0, (size_t)cells};
    BreadApp *app = bread_app_open(&options);
    if (!app) { fprintf(stderr, "%s\n", bread_app_error()); return 3; }
    while (!stopping) {
        if (bread_app_surface(app, 100, BRT_CAN_BACK) < 0) break;
        BrtInput event;
        int ready = bread_app_poll(app, -1, &event);   /* until something happens */
        if (ready < 0) break;
        if (ready && event.kind == BRT_INPUT_STATE) { /* focus changed */ }
        if (ready && event.kind == BRT_INPUT_COMMAND && event.command == BRT_COMMAND_BACK)
            bread_app_home(app);
        BrtState state;
        if (!bread_app_state(app, &state) && state.focused && state.surface_current) {
            BreadAppFrame frame = {.text = "hello"};
            size_t extent, occupied;
            bread_app_present(app, &frame, &extent, &occupied);
        }
    }
    while (bread_app_close(app) == 1) { BrtInput ignored; bread_app_poll(app, 10, &ignored); }
    return 0;
}
```

| Call | Purpose |
| --- | --- |
| `bread_app_open` | Registers the application under its activity number and D-Bus service name, which must match its registry file. Activity 0 means the number Baker passes in `BREAD_ACTIVITY`. A name or service name left `NULL` or empty means the one Baker passes in `BREAD_APP_NAME` or `BREAD_SERVICE` (bread-menuext 0.3-2 and runtime 0.3-7), so an application needn't repeat its registry file. See [When opening fails](#when-opening-fails). |
| `bread_app_surface` | Declares the current view of a surface root and its input flags: `BRT_CAN_BACK`, `BRT_DISMISS_ANY`, `BRT_RAW_TERMINAL`, `BRT_EDITING`, and from 0.3-5 `BRT_RAW_CELLS`, `BRT_EDIT_KEYS` and `BRT_RECOVER_OVERFLOW`. See [Changing the view](#changing-the-view). |
| `bread_app_poll` | Pumps the firmware and returns one input, waiting up to the given milliseconds for something to happen (a key, an event, a firmware callback finishing, a bus message, a timeout due) when there is none yet: -1 waits until something does, and 0 never waits. Returns 1 with an input, 0 otherwise, -1 on error. A signal also ends the wait. Before runtime 0.3-7 it slept the whole time, at most 1000 ms. |
| `bread_app_poll_fds` | (Runtime 0.3-7.) For an application with descriptors of its own: the runtime's descriptors to `poll(2)` together with them, and the time until the runtime next has work due (-1: none). After the wait, call `bread_app_poll` with 0. |
| `bread_app_state` | Reports whether the application is focused (`focused`), whether its root is current (`root_current`), and whether the current screen is one of its surfaces, the root or a pushed one (`surface_current`, with its id in `current`). |
| `bread_app_present` | Shows a frame on the top screen when it is a surface: text, optional speech text, cursor, and dots added to cells. Returns 1 when shown, 0 when not now (draw again after the next state change), -1 when the text can never be shown. Present only while focused and `surface_current`. |
| `bread_app_argument` | Reads the launch argument for the current focus; see [Opening files](#opening-files). |
| `bread_app_home` | Returns to the main menu. |
| `bread_app_focus` | Moves focus to another running activity. |
| `bread_app_close` | Closes the application. A result of 1 means native handlers are still finishing: poll and retry. |
| `bread_app_error` | Text of the last error. |

Inputs arrive as `BRT_INPUT_COMMAND` (navigation commands such as
`BRT_COMMAND_NEXT` and `BRT_COMMAND_SELECT`), `BRT_INPUT_TEXT`, `BRT_INPUT_RAW`
(terminal keys, with `BRT_RAW_TERMINAL`), `BRT_INPUT_ROUTE` (a routing key's
cell index) and `BRT_INPUT_STATE` (focus changed). After a state change, call
`bread_app_state` and redraw.

Baker starts the registry's `exec` command in the background. It passes no
command-line arguments beyond those written in `exec`. The existing
applications take `--daemon` to detach and write their errors to a log file.

The calls in the sections below that need a newer runtime name the
`bread-app-runtime` version that has them, such as 0.3-5; see
[Packaging](#packaging).

### Input fields

| Field | Meaning |
| --- | --- |
| `kind`, `command` | The kind of input, and for `BRT_INPUT_COMMAND` the command. |
| `type` | The firmware event type: 1 a typed character, 2 a key combination. 0 for `BRT_INPUT_STATE`. |
| `state` | The press state, 1 or 255. Releases and held keys are never delivered. |
| `aux`, `source` | The low 8 bits of the firmware event's remaining words, as it sent them. Their meaning, and which values each keyboard sends, is not established: do not rely on them. |
| `value` | `COMMAND` and `RAW`: the key's code, the same codes as `bread_app_keys` and `bread_app_key_command` use, kept when a command is resolved. `ROUTE`: the zero-based physical cell (0 to 126). `TEXT`: a Unicode code point. |
| `generation` | The runtime generation when `bread_app_poll` returned the input, not when the key was pressed. |
| `focus_epoch` | The focus epoch when the key was pressed. Inputs from an older epoch are dropped. |

Keys bound to the firmware's global commands (in its `PlatformBaseApp`,
`BaseApp` and `baker` keymaps) are never delivered. A key combination is
resolved in this order:

1. Exit, with `BRT_CAN_BACK`: `BRT_COMMAND_BACK`.
2. A routing key: `BRT_INPUT_ROUTE`.
3. With `BRT_EDITING`, the firmware's `EditPrompt` keys: `BackSpace`,
   `DeleteChar`, `Tab` and `Enter` become `BACKSPACE`, `DELETE`, `TAB` and
   `SELECT`, and `BrailleSpace` and `QwertySpace` become the text `' '`.
4. `Container` `PrevLine`, `NextLine`, `MoveFirst` and `MoveLast` become
   `PREVIOUS`, `NEXT`, `FIRST` and `LAST`; `Prompt` `PanLeft` and `PanRight`
   become `PAN_LEFT` and `PAN_RIGHT`; `BasicAction` `Enter` becomes `SELECT`.
   With `BRT_EDITING|BRT_EDIT_KEYS` (0.3-5), this step is skipped for a key
   that `EditPrompt` binds to anything else, such as a word or paragraph move,
   so it stays `RAW`.
5. Anything else is `BRT_INPUT_RAW` with `BRT_RAW_TERMINAL`. Otherwise the
   firmware handles it, normally with its invalid-key sound.

Which physical keys give each command depends on the reader's keymap. Apps
ignore commands they do not know. To name a key's binding in any keymap
context, call `bread_app_input_command(app, &input, "EditPrompt", name, sizeof name)`
on a `COMMAND` or `RAW` input (0.3-5). It returns 1 with the command name, 0
when the context has none, and -1 on error. It resolves the event as it
arrived, where `bread_app_key_command` resolves a key code as a synthesized
press. An editor can push its surface with
`BRT_EDITING|BRT_EDIT_KEYS|BRT_RAW_TERMINAL|BRT_CAN_BACK` and implement word
and line moves on the `EditPrompt` names its `RAW` inputs resolve to.

### Typing

On a surface, a typed braille cell arrives as `BRT_INPUT_TEXT` whose `value`
is a Unicode code point:

- The runtime looks the cell up in the device language's computer braille
  table, whatever grade the user reads. A cell that the table spells with
  several characters arrives as several `TEXT` inputs.
- A blank cell is `' '`.
- Dot 8 alone arrives as `BRT_COMMAND_SELECT` and dot 7 alone as
  `BRT_COMMAND_BACKSPACE`, as do Enter and Backspace where the keymap binds
  them.
- With `BRT_EDITING`, the firmware's editing keys also arrive as
  `BRT_COMMAND_DELETE` and `BRT_COMMAND_TAB`, and Space as `' '`.

The user's contracted braille is not applied to typing. To get the cells
themselves, add `BRT_RAW_CELLS` (0.3-5): each typed cell then arrives as
`BRT_INPUT_TEXT` with `value` U+2800 plus its dots (bit 0 dot 1 ... bit 7 dot
8), dot 7 and dot 8 alone included. Key combinations are unchanged. Translate
what was typed with `bread_app_backtranslate_cells(app, cells, count, 0, text, capacity)`,
which uses the table the firmware uses for the display, so the user's grade and
language apply (pass 1 for computer braille). Translate a word or line at a
time, since capital signs, number signs and contractions depend on the cells
around them. It returns the number of code points, or -1; a capacity too small
names the size needed in `bread_app_error`.

Before 0.3-5, a cell that the firmware sent with its 0x10000 bit set reached
the application untranslated, as `TEXT` 0x128xx. From 0.3-5 the bit is cleared
and the cell is handled like any other.

### Routing keys and frames

A `BRT_INPUT_ROUTE` names a physical cell of the frame that was on the display
when the key was pressed. Keys wait in a queue until `bread_app_poll`, so an
application that presents between polls can receive a route for an older frame.
Either present at most once per poll, after handling all that poll's inputs, or
compare serials (0.3-5): `bread_app_frame_serial` is the serial of the last
frame written to the display, which an unchanged frame keeps, and
`bread_app_input_frame` is the serial of the frame shown when the input
`bread_app_poll` last returned was pressed (0 for a `STATE`). Read
`bread_app_frame_serial` right after `bread_app_present`, and ignore or remap a
route whose frame is older than the one the application mapped.

### Braille translation

`TEXT` in a frame is translated by the firmware's braille translation service,
with the table the firmware uses for the display (the user's language and
grade), or its computer braille table with `computer`. A frame keeps no
position information: `cursor`, `pan` and `dots` count physical display cells
after translation, not text positions. To work with text positions, translate
with `bread_app_braille`; see [Braille positions](#braille-positions).

Present after every poll. A present with unchanged text is cheap: translations
are cached, an identical frame is not written again, and the frame is
translated again when the user's braille table changed. A frame presented
after any screen change is spoken again, even if unchanged.

An application that keeps anything it translated or measured itself can watch
the firmware's translation revision (0.3-5).
`bread_app_translation_revision(app, &revision)` returns 0 with the revision,
which changes when the braille table, grade or language does, and on other
display-profile changes. The first call also opts in: from then on
`bread_app_poll` reports a `BRT_INPUT_STATE` when the revision changes, so the
application translates again and redraws.

### Braille positions

An editor needs to know which cells each character produced: to place the
cursor, to mark a selection, to pan, and to turn a routing key back into a text
position. With contracted braille this is not one cell per character. In grade
2, "standing" is three cells (st, and, ing), a capital or number sign belongs to
the character after it, and the translator collapses whitespace: two spaces
become one cell and three become two, even in grade 1. Ask the runtime
(0.3-6) instead of guessing:

```c
BreadBraille *b = bread_app_braille(app, line, strlen(line), 0, cursor);
```

It translates `size` bytes of UTF-8 (without NUL, at most 65536 bytes) exactly
as a frame's `text` would be shown, with the display table, or computer braille
with `BREAD_BRAILLE_COMPUTER`. Text positions count code points as the runtime
decodes them, a control character (tab, line break) counting as one and shown
as a space, from 0 to `bread_app_braille_length(b)`, the end. `cursor` is a
text position; it is clamped to that range, and does not change the cells. It
returns NULL with `bread_app_error` on failure, including a translator that
names no table. Free the object with `bread_app_braille_free` before
`bread_app_close`.

| Call | Returns |
| --- | --- |
| `bread_app_braille_cells(b, &count)` | The cells (bit 0 dot 1 ... bit 7 dot 8), owned by the object. |
| `bread_app_braille_cursor_cell(b)` | The cell of `cursor`, known without a further call. |
| `bread_app_braille_cell_of(b, index)` | The first cell of text position `index` (the end is `count`), or -1. Characters translated together share their group's first cell, so it never decreases but can stay the same. |
| `bread_app_braille_text_of(b, cell, &first, &last)` | The first text position whose cell is at least `cell` (0 to `count`), or -1. `first` and `last` (either may be NULL) get the text range of the group that produced `cell`. For a later cell of a group, such as the letter after a capital sign, the return value is the next group and `first` is the character the cell belongs to. |
| `bread_app_braille_length(b)` | The number of text positions before the end. |
| `bread_app_braille_grade(b)` | 0 for computer braille, else 1 or 2, as the translator reports its table. |
| `bread_app_braille_revision(b)` | The translation revision when it was translated. |
| `bread_app_braille_exact(b)` | 1: every position comes from the firmware's translator. |

An editor uses it on every frame:

1. Translate the line it shows, with the text cursor. When only the cursor
   moves, keep the object and take `bread_app_braille_cell_of(b, cursor)`.
   Translate again when the line changes, or when
   `bread_app_translation_revision` no longer equals
   `bread_app_braille_revision(b)`. Opting in to the revision also brings a
   `STATE` when it changes.
2. Choose `pan` so that the cursor's cell shows, for example `cell / width *
   width`.
3. Copy `cells[pan]` to `cells[pan + width - 1]` into a `width`-byte array (0
   past the end), add dots 7 and 8 over a selection, from
   `bread_app_braille_cell_of` of its two edges, and present it as `dots` with
   `text` "":

   ```c
   BreadAppFrame frame = {.text = "", .dots = window, .cursor = cursor_cell - pan,
                          .cursor_visible = 1, .speech_text = line};
   ```

   With `text` "" the display shows these cells alone, so what the user reads
   is exactly what the map describes.
4. Map a `ROUTE` input on cell `value` with
   `bread_app_braille_text_of(b, pan + value, &first, &last)`, clamping
   `pan + value` to `count` first for a key past the end of the text, and put
   the cursor on `first`. Check `bread_app_input_frame` as described in
   [Routing keys and frames](#routing-keys-and-frames).
5. At a pan edge, `bread_app_braille_text_of(b, pan, &first, &last)` names the
   first character a window starting at `pan` shows, and
   `bread_app_braille_cell_of(b, first)` the start of its group, to start the
   window on a whole group.

Both position calls fail with -1 for a position or cell out of range. They fail
for good, for that object, if the translator's answers disagree: cells that
changed between calls, or positions that are not monotone. Translate again
then.

Performance. `bread_app_braille` makes two translator calls, one to name the
table and one to translate (only the first for empty text). Measured on NLS
eReader 3.1 and Braille Reader 2.6, one translation from the runtime takes
about 2 ms (1.8 to 6 ms observed), and a whole object about 3 ms. With
computer braille the translator returns every position at once, so `cell_of`
and `text_of` cost nothing more. With grade 1 or 2 it returns only the
cursor's position, so each new position `cell_of` is asked for costs one call
and is then kept, and `text_of` costs about 2 × log2(length) calls the first
time (about 14 for a 100-character line, about 30 ms), fewer once positions
around it are known. On the device, `cell_of` over every position of "the
knowledge" (12 calls) took 23 to 55 ms. Translate a line or paragraph rather
than a whole document, keep the object while the text and revision are
unchanged, and pass the cursor to `bread_app_braille`, since its cell comes
free.

### Lost input

Typing is queued until `bread_app_poll`, so poll at least every few hundred
milliseconds, even while working. Input is dropped:

| Where | When | Reported |
| --- | --- | --- |
| The surface's key queue | Focus or the screen changes, including a key pressed while it changes. | By the `STATE` that follows. |
| The surface's key queue | `bread_app_surface` with a new view id or new flags. See [Changing the view](#changing-the-view). | No. |
| The surface's key queue | More than 128 unread keys. | Fatal by default: the queue is emptied, every later key is swallowed and every later poll fails with "native input queue overflow; restart application". With `BRT_RECOVER_OVERFLOW` (0.3-5) the queue is emptied, counted, and reported as a `STATE`, and the surface goes on. |
| The rest of a cell spelled with several characters | Focus or the screen changes before it is read. | By the `STATE`. |
| A typed cell | The translator fails or spells it with more than 32 characters. | No. |
| The widget event queue | Past 64 events, superseded cursor moves and then keys. Closes, answers, Exit, activations, menu and system events, and each screen's latest cursor position, are always kept. | Logged to standard error. |

`bread_app_lost` (0.3-5) returns how many inputs and widget events were
dropped since the application last asked, and clears the count.

### Changing the view

`view_id` names what the root surface shows, for the application's own use.
Calling `bread_app_surface` again with the same id and flags does nothing, so
the loop above can call it every turn. A different id, or only different flags,
discards every key not yet returned by `bread_app_poll`, with no `STATE`
(`bread_app_lost` counts them). Change the view only between polls, after
handling its keys.

`bread_app_surface` sets the root's flags only. A surface pushed with
`bread_app_push_surface` keeps the flags it was pushed with, and calling
`bread_app_surface` with a new id or flags while one is on top changes nothing
it shows but still discards its keys. In a widget application it fails.

Runtimes before 0.3-5 refuse `BRT_RAW_CELLS`, `BRT_EDIT_KEYS` and
`BRT_RECOVER_OVERFLOW` with -1, so setting one of them also tells the
application whether the runtime has it.

### Limits

| Item | Limit |
| --- | --- |
| Frame `text` | Valid UTF-8, at most 65536 bytes. Otherwise `bread_app_present` returns -1 (0.3-5; earlier runtimes return 0, the same as "not now"). |
| Control characters in `text` | Each shows as one space, so tabs and line breaks are not kept. |
| Translated cells of a frame | 262144. |
| `speech_text` | No SDK limit. |
| `dots` | Exactly `bread_app_cells()` bytes, 20 or 40. |
| One typed cell's text | 32 code points. |
| `bread_app_backtranslate_cells` | 262144 cells. |
| `bread_app_braille` text | Valid UTF-8 without NUL, at most 65536 bytes, the same as a frame's `text`. Otherwise NULL. |
| Screen stack | 32 screens, then "too many screens". |
| File picker | One open at a time; it needs 5 free places on the screen stack. 16382 entries per folder. |
| Answered dialogs kept until the next poll | 32. More are destroyed at once and cannot be read. |
| Rows per `bread_app_rows` call | 16384. No SDK limit on label length. |
| `bread_app_keys` codes | 1024. |
| Text read back from value dialogs, editors and text fields | No SDK limit; the calls return the full length, like `snprintf`. |
| Launch arguments | 32 pairs, keys of at most 64 bytes, values of at most 4096 bytes; otherwise all are rejected. |
| Surface key queue | 128 unread keys (see [Lost input](#lost-input)). |
| Widget event queue | 64 in the SDK, 256 in the native layer, for droppable events. |
| Translator | Each call times out after 1000 ms; a changed frame takes two calls, as does `bread_app_braille` (one for empty text); see [Braille positions](#braille-positions) for the position calls. |

The firmware's own limits on editor, value dialog and text field text, and on
row labels, are not known.

### When opening fails

On failure `bread_app_open` returns NULL with `bread_app_error` set, and leaves
nothing for the application to free or close. The application may call it
again. A retry first finishes closing what the failed attempt left, and until
then fails with "prior failed open is still closing". From 0.3-5, activity 0
still means the number Baker passed, although `BREAD_ACTIVITY` is removed from
the environment at the first attempt; with older runtimes a retry with
activity 0 always fails with "invalid app metadata".

There is one application per process. After `bread_app_close` returns 0, the
process may open again. A failure late in opening can leave Baker believing the
activity is running until the process exits, so exit rather than retry in a
loop.

### Saving state

The runtime installs no signal handlers: the process keeps the default actions
unless the application sets its own, and no SDK event announces a shutdown.

- Save at every `BRT_INPUT_STATE` after which `bread_app_state` reports
  `focused == 0`: the user has left the application.
- Handle `SIGTERM` and `SIGINT` in the application. Set a flag in the handler,
  then save and loop `bread_app_close` from the main loop. Do not call SDK
  functions from a signal handler.

What the reader sends an application at power-off, standby or a low-battery
shutdown has not been established.

## Widgets and screens

SDK ABI 2 wraps the firmware's own lists, toggles, text fields, dialogs,
document reader and wait screen. An application built from them looks, sounds
and navigates like the stock applications. The firmware moves the cursor, pans,
jumps to a row by its first letter and handles Exit. The application learns what
happened through events.

Open with `BREAD_APP_WIDGETS` in `BreadAppOptions.flags`. Screen 0, the root,
is then a list of native rows instead of a surface, and `bread_app_surface`
does not apply to it.

```c
BreadAppOptions options = {"notes", "com.humanware.app.notes", 0, (size_t)cells, BREAD_APP_WIDGETS};
BreadApp *app = bread_app_open(&options);
BrtRow rows[] = {{1, "new note"}, {2, "close"}};
bread_app_rows(app, 0, rows, 2);
while (!stopping) {
    BrtInput input;
    if (bread_app_poll(app, -1, &input) < 0) break;
    BreadEvent event;
    while (bread_app_event(app, &event) == 1) {
        if (event.kind == BREAD_EVENT_ACTIVATED && event.screen == 0 && event.row == 1)
            bread_app_value(app, 10, "title", "", BREAD_TEXT_OK, BREAD_TEXT_CANCEL, 0);
        else if (event.kind == BREAD_EVENT_ACTIVATED && event.screen == 0 && event.row == 2)
            bread_app_home(app);
        else if (event.kind == BREAD_EVENT_ANSWERED && event.screen == 10 && event.value == 1) {
            char title[256];   /* the call returns the full length, like snprintf */
            int length = bread_app_value_text(app, 10, title, sizeof title);
            if (length >= 0 && (size_t)length < sizeof title) create_note(title);
        }
    }
}
```

After each `bread_app_poll`, read every event with `bread_app_event`. Each
names its screen and, where it applies, a row id and a value. A cursor move
replaces the one still queued for the same screen. Past 64 queued events,
superseded cursor moves and then keys are dropped and logged. Closes, answers,
Exit, activations, menu and system events, and each screen's latest cursor
position, are always kept, past 64 if need be.

From runtime 0.4-5, an event that comes while the firmware is still handling a
key (its callback still running) waits until it has finished: the firmware
refuses an application's speech and sounds until then, so an answer to the
event, such as a spoken word or an error tone, would go unheard. The runtime
wakes the application when the callback finishes. Before 0.4-5, an application
woken during the callback for some other reason, such as a timer or one of its
own descriptors, got the event early and its answer could be lost.

| Event | When |
| --- | --- |
| `BREAD_EVENT_ACTIVATED` | Enter on an action row, a toggle flipped, a text field committed or a choice changed. |
| `BREAD_EVENT_BACK` | Exit on a root list that keeps it (`bread_app_can_back`) or on a screen pushed with `BREAD_SCREEN_MANUAL_BACK`. |
| `BREAD_EVENT_CLOSED` | A screen was closed by Exit, or a message timed out. It is already popped. |
| `BREAD_EVENT_ANSWERED` | A question, choice list, value dialog or form was answered. It is already popped. |
| `BREAD_EVENT_FOCUSED` | The cursor moved to another row. |
| `BREAD_EVENT_MENU` | The context-menu key, with the focused row, on a list screen or (from runtime 0.3-7) a form. Answer it with a menu such as `bread_app_ask_choice`. |
| `BREAD_EVENT_KEY` | A key the screen takes with `bread_app_keys`. |
| `BREAD_EVENT_SYSTEM` | The answer to a system question from `bread_app_system`. |
| `BREAD_EVENT_CHANGED` | A document's unsaved state changed (0.4-1); see [Document editor](#document-editor). |
| `BREAD_EVENT_CURSOR` | A key moved a document's cursor (0.4-1), coalesced. |
| `BREAD_EVENT_FILE` | A file picker renamed or deleted a file or folder (0.4-2); see [File picker](#file-picker). |

These calls work on a list screen, the root or one pushed over it.

| Task | Calls |
| --- | --- |
| Set the rows | `bread_app_rows` |
| Change rows in place | `bread_app_insert_row`, `bread_app_remove_row`, `bread_app_move_row` (runtime 0.3-7), `bread_app_label`, `bread_app_cursor` |
| Add widgets | `bread_app_add_toggle`, `bread_app_add_text`, `bread_app_add_choice`, `bread_app_add_status`, `bread_app_add_progress` |
| Change widgets | The matching `bread_app_set_*` call, or `bread_app_update_progress` for a progress row |
| Read widgets back | `bread_app_toggle_state`, `bread_app_text_value`, `bread_app_choice_value` |

Changes apply to a showing screen at once. Inserting or removing rows keeps the
reader on the row they were on.

The application's screens form a stack. The application pushes screens over the
root with ids of its choosing, unique among the open screens, and the top one
shows from the next `bread_app_poll`. Exit closes the top screen, unless it was
pushed to handle Exit itself.

| Call | Purpose |
| --- | --- |
| `bread_app_push` | Pushes another list screen. Exit closes it to the one below. With `BREAD_SCREEN_MANUAL_BACK`, Exit arrives as `BREAD_EVENT_BACK` instead and the application pops it. |
| `bread_app_pop` | Closes a screen and every screen above it, without an event. |
| `bread_app_can_back` | Makes Exit on the root list arrive as `BREAD_EVENT_BACK` while the application stays open. By default Exit on the root leaves the application. Use it for an application that shows its own pages on the root list, as Package Manager does. |
| `bread_app_message` | Shows one row of text, dismissed by a key or after a timeout. |
| `bread_app_ask` | Shows the firmware's question dialog with a confirm and a cancel row. |
| `bread_app_ask_choice` | Shows a list of choices. Choosing one answers with its row. |
| `bread_app_value` | Shows a dialog with one text field. Read it with `bread_app_value_text` when its answer arrives: it stays readable until the next poll after the answer arrives, or until the screen it returned to closes, whichever is first. |
| `bread_app_form` | Shows a dialog holding the widgets the application adds to it. Their values stay readable after the answer as a value dialog's do. From runtime 0.3-7, widgets can be removed and moved while it shows, and `bread_app_cursor` reaches its confirm and cancel rows (the number of widgets, and one more). From 0.4-5 it also takes action rows, inserted with `bread_app_insert_row` among its widgets and relabelled with `bread_app_label`: Enter on one is `BREAD_EVENT_ACTIVATED` and the form stays open with its fields as the user left them, so the application can open something over it, such as an editor for a long field, and come back. |
| `bread_app_editor` | Shows the firmware's full-screen text editor. Read its text with `bread_app_editor_text` when it closes: like a value dialog's answer, it stays readable until the next poll after it closes, or until the screen it returned to closes. |
| `bread_app_document` | Shows long read-only text in the firmware's document reader. |
| `bread_app_wait` | Shows the firmware's wait screen while the application works. `BRT_WAIT_PERCENT` adds a percentage and `BRT_WAIT_STEP` a step. Update the message with `bread_app_set_wait`, the percentage with `bread_app_progress` and the step with `bread_app_step`. Pop it when the work is done. Exit closes it, which the application may treat as cancelling. |
| `bread_app_push_surface` | Pushes a screen that the application draws with `bread_app_present` and takes keys for. Widget and surface applications can both push one. Its flags are those of `bread_app_surface`, fixed while it is open, and typing on it works as on the root (see [Typing](#typing)). |

`bread_app_toast` shows a notification over whatever is current, even while the
application is in the background. `bread_app_speak` speaks from any screen while
the application is in the foreground.

The firmware translates any label that is one of its message ids into the
reader's language. `app.h` names the general-purpose ones as `BREAD_TEXT_*`,
such as `BREAD_TEXT_OK`, `BREAD_TEXT_CANCEL`, `BREAD_TEXT_PLEASE_WAIT` and
`BREAD_TEXT_COMPLETED`. `bread_app_translate` returns their text.

### Document editor

`bread_app_doc` (bread-app-runtime 0.4-1) pushes the firmware's own document
view, the one the stock text and braille editors use, over the top screen. The
user edits with the firmware's keys: moves, selection, typing, find and
replace, copy, cut and paste, routing keys and panning. The application loads
and saves files itself.

```c
bread_app_wait(app, 9, BREAD_TEXT_LOADING, 0);          /* 1 MB takes about 1 s */
bread_app_doc(app, 10, 0);
/* after the next bread_app_poll: */
if (bread_app_doc_set_text(app, 10, text, size, cursor, SIZE_MAX) < 0) { /* "document busy": retry after a poll */ }
bread_app_pop(app, 9);
```

| Call | Purpose |
| --- | --- |
| `bread_app_doc` | Pushes a document. Flags: `BREAD_DOC_READ_ONLY`, `BREAD_DOC_BRAILLE` (six-dot cells, untranslated; refuse typed dots 7 and 8 with `bread_app_doc_filter`), `BREAD_DOC_COMPUTER` (computer braille instead of the user's grade), `BREAD_DOC_CONFIRM_DELETE`, `BREAD_DOC_BRACKETS`. |
| `bread_app_doc_set_text`, `bread_app_doc_text` | Replace or read the whole text, UTF-8. The text buffer is the caller's to `free()`. |
| `bread_app_doc_state` | Length, cursor, selection, display window, changed, read-only, CRLF. Set `size` first. |
| `bread_app_doc_set_cursor`, `bread_app_doc_select`, `bread_app_doc_replace` | Move the cursor and display, select, replace the selection. Positions are code points. |
| `bread_app_doc_set_changed`, `bread_app_doc_set_flags` | Clear the changed state after a save; change flags. |
| `bread_app_doc_command` | A firmware command, as the stock menus run it: find, find next and previous, replace, copy, cut, paste, select all, mark, cancel selection, insert date or time. |
| `bread_app_doc_brf`, `bread_app_doc_paginate` | BRF page layout, and the text paginated as it will be saved. |
| `bread_app_doc_bookmark`, `bread_app_doc_bookmark_go`, `bread_app_doc_bookmark_remove`, `bread_app_doc_bookmarks`, `bread_app_doc_set_bookmarks` | The firmware's bookmarks, numbered 1 to 98: insert (at the start of the word at the cursor, as the stock editors do), go to, remove, list and replace them. The firmware keeps one list for the application, shared by its documents, and moves the positions as the text changes; it does not keep them for a file, so an application that wants them back sets them again. |
| `bread_app_doc_filter` | Typed braille cells with any of the given dots arrive as `BREAD_EVENT_KEY` with the cell instead of being typed; the application refuses them with its own message or types them itself. |
| `bread_app_perkins` | Turns the firmware's six-key (Perkins) entry on a QWERTY keyboard on or off, as the stock braille editor does. It applies to the whole device: turn it off when the application loses focus. The runtime turns it off when the application closes. |
| `bread_app_doc_position` | The cursor's page, line and column in a braille document with a BRF page layout, as the firmware's "where am I" computes them. |

In a document, Exit is always `BREAD_EVENT_BACK` and the document stays on top
until the application pops it, so it can ask to save first. The context-menu
key is `BREAD_EVENT_MENU` (row 0, the cursor as value). `BREAD_EVENT_CHANGED`
reports each change of the unsaved state. `BREAD_EVENT_CURSOR` reports the
cursor after a key moved it, coalesced.

Every `bread_app_doc_*` call is synchronous. The firmware's document takes no
locks, so a call waits up to 250 ms for a key being handled to finish, and
fails with "document busy" if it does not. A call on a document pushed in the
same turn also fails with "document busy" until the next poll has built it.
Retry after the next `bread_app_poll`. Keys pressed during a call wait for it.

On the NLS eReader 3.1 emulator, setting 1 MB takes about 1.1 s,
reading it about 0.1 s, moving the cursor to its middle about 0.17 s.
`BREAD_DOC_COPY`, `BREAD_DOC_CUT` and `BREAD_DOC_PASTE` return at once and say
"copied", "cut" or "pasted" with a toast. Save at the state change that
reports `focused == 0` (see [Saving state](#saving-state)).

A document shows the user's braille grade, or computer braille with
`BREAD_DOC_COMPUTER`. NLS eReader 3.0.1 refuses documents.

## File picker

`bread_app_pick_file` (0.4-2) shows the stock text and braille editors' file
screens: their Open browser, their Save As form, their folder chooser and the
browser's context menu. They are built from the reader's own rows, dialogs,
choice lists and messages, so they look, sound and navigate like the stock
editors'. The picker only chooses a path. The application opens, reads and
writes the file itself.

```c
static const char *const types[] = {"txt", "brf", NULL};
BreadPick pick = {sizeof pick, BREAD_PICK_OPEN, BREAD_PICK_MANAGE,
                  saved_folder, saved_name, NULL, NULL, NULL, types, NULL};
bread_app_pick_file(app, 20, &pick);
/* ... after a poll ... */
if (event.kind == BREAD_EVENT_ANSWERED && event.screen == 20 && event.value == 1) {
    char path[4096];
    if (bread_app_picked_path(app, 20, path, sizeof path) < (int)sizeof path) open_document(path);
    bread_app_picked_text(app, 20, BREAD_PICKED_FOLDER, saved_folder, sizeof saved_folder);
    bread_app_picked_text(app, 20, BREAD_PICKED_NAME, saved_name, sizeof saved_name);
}
```

The picker is pushed as the screen given, like any other screen. It reports
only its answer, `BREAD_EVENT_ANSWERED` with value 1 (chosen) or 0
(cancelled), and has already been popped when the answer arrives. The answer stays readable until
the next `bread_app_poll`, as a value dialog's does. `bread_app_pop` closes it
without an answer. Only one picker can be open at a time, and it needs room for
five more screens on the stack. Screen ids 0xFFFFFF00 to 0xFFFFFFFE are its own
and every call that creates a screen refuses them.

Set `size` to `sizeof(BreadPick)`. A runtime refuses a request smaller than its
own `BreadPick`, and a larger one whose extra fields are not zero.

| Mode | Screens |
| --- | --- |
| `BREAD_PICK_OPEN` | Folders first, then the files `filter` admits, then "go to parent". Enter on a folder opens it and Enter on a file answers 1. Exit and "go to parent" go up a level, the cursor on the folder just left, and from a medium's root to the storage list: internal storage, then each USB stick or SD card. Exit there answers 0. |
| `BREAD_PICK_FOLDER` | Folders only, "go to parent", then "select folder", which answers 1 with the folder shown. |
| `BREAD_PICK_SAVE` | The Save As form: "filename", editing when it opens, then "save", "cancel", "change path" and the destination folder. Enter in the field, or "save", checks the name as the stock editor does. A refusal shows its message ("file name cannot be empty", "invalid character", "invalid name", "write protected", "missing folder") and returns to the field. A file that exists asks "do you want to overwrite?"; a folder of that name is refused. "change path" (or Enter on the folder row) is a folder chooser starting at `start`. "cancel", or Exit, answers 0. |

| Field | Meaning |
| --- | --- |
| `start` | The folder to open in, absolute, or NULL for the documents folder. Pass the folder of the file last opened or saved, as the stock editors do. A folder on no storage medium, or one that no longer exists, opens the documents folder instead. |
| `select` | The name to put the cursor on in `start`. |
| `folder` | `BREAD_PICK_SAVE`'s destination, or NULL for the documents folder. The stock editors save where their browser was last left; to do the same, pass an Open answer's `BREAD_PICKED_FOLDER`. |
| `name` | `BREAD_PICK_SAVE`'s initial name, without extension. |
| `extension` | `BREAD_PICK_SAVE`, required: the extension without the dot. It is appended unless the name already ends with it, ignoring case. |
| `filter` | `BREAD_PICK_OPEN`: a NULL-terminated list of extensions without the dot, matched ignoring case; NULL admits every file. A name without extension is hidden whenever there is a filter. |
| `encoding` | With `BREAD_PICK_ENCODING`, the current encoding's name. |

Names starting with "." or "~" are never shown. Folders are listed by name,
files in the user's file manager sort order; folders and files compare without
regard to ASCII case. A name that is not valid UTF-8 shows a replacement
character for each bad byte, and the answer carries the name's own bytes. A
folder with more than 2000 entries shows the reader's wait screen while it is
listed, and at most 16382 entries are listed.

### Reading the answer

| Call | Returns |
| --- | --- |
| `bread_app_picked_path` | The path, absolute: the file for Open and Save, the folder for the folder chooser; "" when cancelled. Like `snprintf`. |
| `bread_app_picked` | `flags`: `BREAD_PICKED_EXISTS` (the path exists), `BREAD_PICKED_OVERWRITE` (Save, the user confirmed overwriting it), `BREAD_PICKED_REMOVABLE` and `BREAD_PICKED_READ_ONLY` for its medium; `sort`, the order it listed by; `file_size` and `modified` of an existing file. Set `size` first. |
| `bread_app_picked_text` | `BREAD_PICKED_FOLDER`: the folder the browser was left in, also when cancelled ("" at the storage list); Save's destination. `BREAD_PICKED_NAME`: the chosen name, with Save's extension. `BREAD_PICKED_ENCODING`: the encoding chosen in the menu, or else the request's. |

Keep `BREAD_PICKED_FOLDER` and `BREAD_PICKED_NAME` of each file opened or saved
and pass them as `start` and `select` next time, as the stock editors keep
their last path. Browsing elsewhere and leaving without choosing does not
change where they start.

After a Save answer the application writes the file and shows "saved"
(`BREAD_TEXT_SAVED`) itself. The stock editors ask "save opened file?" when a
file is chosen in Open; ask after the answer, and on "cancel" push the picker
again with the same `start` and `select`.

### The menu

With `BREAD_PICK_MANAGE`, the context-menu key on the browser opens the stock
menu: info, rename, sort, where am i, select drive, delete and close (and
"select encoding" with `BREAD_PICK_ENCODING`). The stock shortcut keys work
from the list too: on a braille keyboard Space+I, Backspace+R, Space+V,
Space+dots 1-5-6, Space+D and Backspace+dots 2-3-5-6; on a QWERTY keyboard Ctrl+I, F2,
Ctrl+Shift+V, Ctrl+W, Ctrl+D and Delete. A key the firmware binds to a global
command is left to it.

| Row | What it does |
| --- | --- |
| info | The name, path, type, size, date and attributes of the file or folder. |
| rename | The value dialog with the full name. A name with no extension keeps the file's own. An illegal character is refused ("invalid character") rather than dropped, and a name taken asks "do you want to overwrite?" first; a folder there is refused. |
| sort | Name, size, date or file type. It changes the file manager's own setting (`bread_app_set_file_sort`), shared with the stock editors on Braille Reader 2.6. |
| where am i | The folder, as the stock editors show paths ("storage/documents/"). |
| select drive | The storage list, to go to a medium's root. |
| delete | After "confirm deletion?"; a folder goes with everything in it. |
| select encoding | `BREAD_PICK_ENCODING`: the reader's text encodings, in its order and wording (in English on Braille Reader 2.6: "utf-16", "utf-8", "ansi / windows-1252"), or with `BREAD_PICK_BRAILLE` its braille file encodings (there: ISO-8859-15 and UTF-8). The choice, the encoding's name ("UTF-8", "ISO-8859-15"), is read with `BREAD_PICKED_ENCODING`, also when the picker is cancelled. |

Info, rename and delete play the invalid-key sound on the storage list and on
"go to parent". On a read-only medium rename and delete show "write
protected". A rename or delete arrives as `BREAD_EVENT_FILE` with the picker's
screen and `BREAD_FILE_RENAMED` or `BREAD_FILE_DELETED` as row;
`bread_app_file_change` gives the paths until the next poll, so the application
can follow a renamed open document or mark a deleted one as having no file.

### Storage media

When a USB stick or SD card comes or goes, the picker rebuilds the storage list
and "select drive", and a browser inside a medium that goes returns to the
storage list, closing anything over it. A Save destination on it becomes
the documents folder, with "missing folder". A folder deleted under the browser
is found when it is next listed, and the browser goes up to the nearest folder
that still exists, with "missing folder". When the application comes back into
focus the browser lists its folder again.

### File helpers

These apply the firmware's rules without a picker.

| Call | Returns |
| --- | --- |
| `bread_app_file_name` | Whether a file or folder name is acceptable, as the stock editors judge it: `BREAD_NAME_OK`, `BREAD_NAME_EMPTY`, `BREAD_NAME_INVALID_CHARACTER` (one of `: / \ \| ? * < > "`) or `BREAD_NAME_INVALID` (a reserved name such as "con" or "lpt1.txt", only dots, or no name before the extension). |
| `bread_app_storage` | Storage medium `index`: 0 is internal storage (`/mnt/user/userdata`), then each medium mounted, with its root, its label (a message id such as `Mess_USB`, or the volume label) and `BREAD_PICKED_REMOVABLE` and `BREAD_PICKED_READ_ONLY`. 1, 0 past the last, -1. |
| `bread_app_file_sort`, `bread_app_set_file_sort` | The file manager's sort order, `BREAD_SORT_NAME`, `_SIZE`, `_DATE` or `_TYPE`, shared with the stock file manager and editors. Setting it changes only that value in their settings file, atomically. The NLS eReader 3.1 file manager keeps an order of its own and ignores it. |
| `bread_app_file_alias` | A path as the stock editors show and speak it: "storage/documents/a.txt", "storage/documents/" for a folder, "usb" for a medium's root. |

## Device facts and encodings

These calls (bread-app-runtime 0.4-3) report what the firmware knows about the
device and which file encodings it offers. The application decides what to
show the user, and when.

### Device facts

`bread_app_device` fills a `BreadDevice` (set `size` first): the EEPROM model
id and the firmware's internal model name (`_APHQT40`, `_NLSBR20`...), the
system language (`en_US`, `da_DK`), and the product and version from
`/etc/sw-versions`.

### Encodings list

`bread_app_encodings(app, brf, list, capacity)` lists what the firmware's own
encodings list offers for a text file (`brf` 0) or a BRF file (`brf` 1), for
the system language, in the firmware's order (by value). Each entry has a
`value`, the firmware's name for the encoding, and a `label` in the device's
language. The list is read from the firmware, as the file picker's "select
encoding" lists it, and the call returns 0 where the firmware has none. It
returns the full count, so call once with capacity 0 to size the array. The
strings stay valid until the next call for the same list, or
`bread_app_close`.

## Building

Applications are cross-compiled for ARM hard float and must use only glibc
symbols up to 2.26 (see [Native libraries](firmware.md#native-libraries)).
Build the way Cellshock's `build/build-development-tools.sh` builds Package
Manager:

- `arm-linux-gnueabihf-gcc` with
  `-mcpu=cortex-a5 -mfpu=vfpv3-d16 -mfloat-abi=hard -fno-tree-vectorize`;
- `-Ldist -lbread-app -Wl,--enable-new-dtags,-rpath,/opt/lib/bread-app-runtime`;
- the import libraries from `build/target-imports.py`, so `libdl` and
  `libpthread` symbols bind to the firmware's own libraries;
- `build/glibc-compat.c` for functions whose current glibc versions are
  too new.

`build/check-target-abi.py --policy consumer BINARY` rejects a program that
would fail to load on the reader.

## Menu registration

Install a registry file as `/opt/etc/bread-menu/apps.d/NAME.conf`. It must be a
regular file owned by root, writable only by its owner, and no larger than 4 KB.
For example:

```
app_id=com.example.notes
name=notes
exec=/opt/bin/bread-app-run /opt/lib/notes/notes --daemon
menu=notes
service=notes
extensions=.md|.org
```

| Key | What it does | Rules |
| --- | --- | --- |
| `app_id` | The application's name in the main menu and its activity configuration. | 1-96 characters from letters, digits and `._-`, unique, not starting with `com.humanware.`. Use a reverse-DNS name of your own, such as `com.example.notes`. |
| `id` | The application's activity number, by which Baker launches and focuses it. | Optional, and best left out: `bread-menu sync` then allocates one from 2000 up and keeps it until the registry file is removed. Baker passes the number in `BREAD_ACTIVITY`, whether it starts the application from its activity number or through the generated launcher, so open activity 0. An explicit `id` is 100 to 65535; 1000-1999 are reserved for system applications (Cellshock's and the NLS editors'). Required in `/etc/bread-menu/apps.d`. |
| `name` | Baker's internal name for the activity, shown in its logs. | 1-64 characters from letters, digits, space and `._-+()`. |
| `exec` | The command Baker runs to start the application, and the command in the generated launcher. Baker adds no arguments. | Absolute path, run through `/bin/sh`, no shell metacharacters. Start it with `/opt/bin/bread-app-run`, which checks that native applications may start on this boot. |
| `menu` | Adds a main-menu item with this label. Without it, the application has no menu entry. | Same characters as `name`. Requires `service`. |
| `group` | Puts the menu item in a main-menu folder instead of the main list. See [Menu folders](#menu-folders). | Optional. Same characters as `name`. Requires `menu` and bread-menuext 0.4-2; older versions reject the whole file. |
| `service` | The D-Bus service the application owns, `com.humanware.app.<service>`. Baker delivers focus and file paths to it. It also names the generated files. | `[a-z][a-z0-9_]`, at most 48 characters, unique. The program passes the full name to `bread_app_open`. Without `menu`, only the D-Bus policy is generated. |
| `extensions` | File types the application opens from the file manager. The file manager lists these files and launches the application with the file's path. | Optional. `\|`-separated, such as `.md\|.org`. Each is `.` and 1-15 characters from `a-z0-9_+-`, compared case-insensitively. At most 32. |
| `extensions_mode` | Decides what happens when a stock application already opens the type. `fallback` leaves those types to the stock application; `override` takes them. | Optional, `fallback` by default. Requires `extensions`. |

`menu` and `extensions` are independent, so an application can have a menu
item, file types, or both. The example above has both, so it can be started from
the menu and from a `.md` or `.org` file.

An unknown key, a repeated key or any invalid value rejects the whole file.
Check one with `/bin/sh /opt/lib/bread-menuext/bread-menu check FILE`.

### Menu folders

`group` names the folder an item goes in:

- If the reader's menu already has a folder with that `menuName`, the item goes
  at the end of it. The firmware's own folders are named by message id, so
  `group=Mess_AppOnlineServiceMenu` puts the item in "online services".
- Any other value makes a folder with that label, such as
  `group=development tools`, placed before the clock. Every app with the same
  `group` shares it. `bread-menu` marks the folder with a
  `<!-- bread-menu -->` comment and removes it once nothing is left in it.
- A message id whose folder this model's menu lacks puts the item in the main
  list, since only the firmware makes those folders.

Changing or dropping `group` moves the item on the next `bread-menu sync`.
Otherwise an item stays where it is, so one the user moved by hand stays
there. Folders hold items only, one level deep. When the clock is itself inside
a folder, items without an existing folder go next to the clock instead of
into a new folder.

`bread-menu` generates these files from `menu` and `service`. `<dash>` is the
service name with `_` replaced by `-`.

| File | Contents |
| --- | --- |
| `/usr/bin/bread-<dash>` | Launcher that runs `exec`, with the activity number in `BREAD_ACTIVITY`, `com.humanware.app.<service>` in `BREAD_SERVICE` and `name` in `BREAD_APP_NAME` (the last two from bread-menuext 0.3-2), as Baker's own launches by activity number do. |
| `/mnt/profile/appsConfigs/<service>.xml` | Activity configuration naming the launcher. |
| `/etc/dbus-1/system.d/<dash>.conf` | Lets the application own its service name. |
| `appmenu.xml` and `userprofile/appmenu.xml` | One row in the reader's product: before the clock, or in its `group` folder. |

A registry file with `service` and no `menu` gets the D-Bus policy and no menu
entry. Use it for an application that another application opens, the way
Development Tools starts Braille Shell and focuses its activity.

A registry file without `menu` and `service` registers only the activity and
its file types, and nothing is generated for it.

Generated files and rows are tracked in `/opt/var/lib/bread-menu`. Deleting the
registry file removes them, and removing `menu` removes the launcher,
activity configuration and row. Files changed after generation are kept.
`bread-menu` never overwrites a path or menu row that something else already
uses, and never takes over a file it did not write, even one with the same
contents. It skips that application as a conflict.

## Opening files

The `extensions` key claims file types. With the default
`extensions_mode=fallback`, the application claims only types that no stock
application opens on the reader's model. With `override`, it also takes types
from the stock application. The file manager lists the claimed files and opens
them in the application. [File manager](firmware.md#file-manager) describes
the mechanism.

The application gets no command-line argument for the file. Instead, the focus
change that follows the launch carries the path:

```c
if (ready && event.kind == BRT_INPUT_STATE) {
    char path[4097];
    if (bread_app_argument(app, "content", path, sizeof path) == 1)
        open_document(path);
}
```

`bread_app_argument` returns 1 when it copied the value, 0 when this focus
change has no such key, and -1 on error. The path arrives whichever of the
application's screens is on top. If the application is already running,
opening another file produces a new focus change with the new path. Returning
to the application from the menu or a native dialog carries no argument.
`bread_app_argument` needs `bread-app-runtime (>= 0.3-2)`.

## Packaging

Package the program and its registry file as an Entware ipk for `armv7-3.2`.
Package Manager and Braille Shell build theirs with the `package_app.py` in
each repository.

[breadpkg](https://github.com/LibreBraille/breadpkg) does most of this for
you. Its `menu` step takes the registry keys from `package.yaml`, checks
`app_id` and `id` against the rules above, writes the registry file and the `postinst` and
`prerm` described below, and adds `bread-menuext (>= 0.3-1)`, plus
`bread-app-runtime (>= 0.3-4)` when `exec` starts with `/opt/bin/bread-app-run`.
See its [recipe reference](https://github.com/LibreBraille/breadpkg/blob/main/docs/recipe.md#menu).
The rest of this section describes the package for building it another way.

- `Depends: bread-app-runtime (>= 0.3-1), bread-menuext (>= 0.2-1)`. SDK ABI 2
  starts at 0.3-1.
- Use `bread-app-runtime (>= 0.3-2)` if the application reads launch arguments
  with `bread_app_argument`.
- Use `bread-menuext (>= 0.3-1)` and `bread-app-runtime (>= 0.3-4)` for a
  registry file without `id`, an app_id other than `org.bread.app.<id>`, or activity 0.
- Use `bread-app-runtime (>= 0.3-5)` for `bread_app_input_command`,
  `bread_app_backtranslate_cells`, `bread_app_frame_serial`,
  `bread_app_input_frame`, `bread_app_translation_revision`, `bread_app_lost`,
  the surface flags `BRT_RAW_CELLS`, `BRT_EDIT_KEYS` and
  `BRT_RECOVER_OVERFLOW`, or `bread_app_present` returning -1 for text it can
  never show.
- Use `bread-app-runtime (>= 0.3-6)` for `bread_app_braille` and the other
  `bread_app_braille_*` calls.
- Use `bread-app-runtime (>= 0.3-7)` for polls that wait until something
  happens (-1), `bread_app_poll_fds`, `bread_app_move_row`, removing and moving
  a form's widgets, `BREAD_EVENT_MENU` on a form, and a text field set while
  it is edited. Add `bread-menuext (>= 0.3-2)` to open with no name or service
  name.
- Use `bread-app-runtime (>= 0.4-1)` for `bread_app_doc` and the other
  `bread_app_doc_*` calls, `BREAD_EVENT_CHANGED` and `BREAD_EVENT_CURSOR`.
- Use `bread-app-runtime (>= 0.4-2)` for `bread_app_pick_file` and the other
  file picker calls, the file helpers (`bread_app_file_name`,
  `bread_app_storage`, `bread_app_file_sort`, `bread_app_set_file_sort`,
  `bread_app_file_alias`) and `BREAD_EVENT_FILE`.
- Use `bread-app-runtime (>= 0.4-3)` for `bread_app_device` and
  `bread_app_encodings`.
- Use `bread-app-runtime (>= 0.4-5)` for events handed out only once the
  firmware has finished a key, so that speech and sounds in answer to them are
  heard, and for action rows in a form (`bread_app_insert_row` on a
  `bread_app_form` screen).
- An application that must also run on an older runtime can look the calls up
  with `dlsym` and probe a flag with `bread_app_surface` or
  `bread_app_push_surface`, which refuse an unknown flag with -1.
- Ship the registry file in `opt/etc/bread-menu/apps.d/`, mode 644. opkg takes
  over a registry file that is already on disk.
- `postinst`: run `/bin/sh /opt/lib/bread-menuext/bread-menu sync --require <service>`.
  Exit 0 means done. Exit 3 means the root filesystem is read-only and the entry
  is added at the next boot. Treat any other result as a failure.
- `prerm`: exit 0 on `upgrade`. Otherwise stop the application, rename the
  registry file to `NAME.conf.removing` and run the same sync. If it exits 0 or
  3, delete the renamed file. On any other result, rename it back and exit 1.
- Make `preinst`, `postinst` and `prerm` exit 0 when `IPKG_INSTROOT` or
  `OPKG_INSTROOT` is set.

Menu changes appear after a reboot.

## bread-menu

`S61bread-menuext` runs `bread-menu sync --boot` before Baker and the menu
start, so the menu always matches the registry. A boot with nothing to change
writes nothing.

| Command | Effect |
| --- | --- |
| `bread-menu sync [--require SERVICE]` | Brings generated files and rows in line with the registry. |
| `bread-menu status` | Prints the last result. |
| `bread-menu purge` | Removes everything it generated and its state. |
| `bread-menu check FILE` | Validates one registry file. |

| Exit | Meaning |
| --- | --- |
| 0 | Done. |
| 1 | Error; changes were rolled back. |
| 2 | Usage error. |
| 3 | A target filesystem is read-only; nothing was written. |
| 4 | Done, but some applications were skipped. |
| 5 | The `--require` application is not in its requested state. |

Each run writes `/tmp/bread-menuext.sync.status`, with one line per
application. If power loss interrupts a sync, the next run finishes it or rolls
it back. A menu line that holds more than one element blocks the removal of an
application named on it; split the line or run `purge`. After a firmware update
or a model change, sync keeps existing entries but adds no new ones until
`purge` resets its state.

## Debugging

- Status files in `/tmp`: `bread-menuext.sync.status`,
  `bread-menuext.baker.status`, `bread-menuext.appmenu.status` and
  `bread-menuext.filemanager.status`.
- Firmware logs: `/tmp/baker.log`, `/tmp/appmenu.log` and
  `/tmp/filemanager.log`. Baker logs each launch and the argument it delivers.
- Launch an activity without the menu:
  `dbus-send --system --print-reply --dest=com.humanware.service.baker /activity_mngr hwcommon.activityMngr.launchApp int32:<id> string: boolean:false boolean:true`.
- `/mnt/user/tmp` is emptied at every boot. Keep test files elsewhere.
