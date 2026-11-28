# Developing applications

Native applications run on the reader alongside the stock ones. They show text
on the braille display, take keys from the reader's keyboard, appear in the main
menu, and can open files from the file manager. Cellshock's
[Package Manager](https://github.com/LibreBraille/cellshock/tree/main/packages/package-manager)
is a complete example built from the reader's own widgets, and its
[Braille Shell](https://github.com/LibreBraille/cellshock/tree/main/packages/braille-shell)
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
        if (!bread_app_state(app, &state) && state.focused && state.root_current) {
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
| `bread_app_open` | Registers the application under its activity number and D-Bus service name, which must match its registry file. Activity 0 means the number Baker passes in `BREAD_ACTIVITY`. A name or service name left `NULL` or empty means the one Baker passes in `BREAD_APP_NAME` or `BREAD_SERVICE` (bread-menuext 0.3-2 and runtime 0.3-5), so an application needn't repeat its registry file. |
| `bread_app_surface` | Declares the current view of a surface root and its input flags: `BRT_CAN_BACK`, `BRT_DISMISS_ANY`, `BRT_RAW_TERMINAL`, `BRT_EDITING`. |
| `bread_app_poll` | Pumps the firmware and returns one input, waiting up to the given milliseconds for something to happen (a key, an event, a firmware callback finishing, a bus message, a timeout due) when there is none yet: -1 waits until something does, and 0 never waits. Returns 1 with an input, 0 otherwise, -1 on error. A signal also ends the wait. Before runtime 0.3-5 it slept the whole time, at most 1000 ms. |
| `bread_app_poll_fds` | (Runtime 0.3-5.) For an application with descriptors of its own: the runtime's descriptors to `poll(2)` together with them, and the time until the runtime next has work due (-1: none). After the wait, call `bread_app_poll` with 0. |
| `bread_app_state` | Reports whether the application is focused (`focused`) and showing its own screen rather than a native dialog (`root_current`). |
| `bread_app_present` | Shows a frame: text, optional speech text, cursor, and dots added to cells. Present only while focused and `root_current`. |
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
names its screen and, where it applies, a row id and a value. The queue holds
64 events; past that the oldest are dropped.

| Event | When |
| --- | --- |
| `BREAD_EVENT_ACTIVATED` | Enter on an action row, a toggle flipped, a text field committed or a choice changed. |
| `BREAD_EVENT_BACK` | Exit on a root list that keeps it (`bread_app_can_back`) or on a screen pushed with `BREAD_SCREEN_MANUAL_BACK`. |
| `BREAD_EVENT_CLOSED` | A screen was closed by Exit, or a message timed out. It is already popped. |
| `BREAD_EVENT_ANSWERED` | A question, choice list, value dialog or form was answered. It is already popped. |
| `BREAD_EVENT_FOCUSED` | The cursor moved to another row. |
| `BREAD_EVENT_MENU` | The context-menu key, with the focused row, on a list screen or (from runtime 0.3-5) a form. Answer it with a menu such as `bread_app_ask_choice`. |
| `BREAD_EVENT_KEY` | A key the screen takes with `bread_app_keys`. |
| `BREAD_EVENT_SYSTEM` | The answer to a system question from `bread_app_system`. |

These calls work on a list screen, the root or one pushed over it.

| Task | Calls |
| --- | --- |
| Set the rows | `bread_app_rows` |
| Change rows in place | `bread_app_insert_row`, `bread_app_remove_row`, `bread_app_move_row` (runtime 0.3-5), `bread_app_label`, `bread_app_cursor` |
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
| `bread_app_value` | Shows a dialog with one text field. Read it with `bread_app_value_text` when its answer arrives: it stays readable until the next poll, or until the screen it returned to closes, whichever is first. |
| `bread_app_form` | Shows a dialog holding the widgets the application adds to it. Their values stay readable after the answer as a value dialog's do. From runtime 0.3-5, widgets can be removed and moved while it shows, and `bread_app_cursor` reaches its confirm and cancel rows (the number of widgets, and one more). |
| `bread_app_editor` | Shows the firmware's full-screen text editor. Read its text with `bread_app_editor_text` when it closes: like a value dialog's answer, it stays readable until the next poll, or until the screen it returned to closes. |
| `bread_app_document` | Shows long read-only text in the firmware's document reader. |
| `bread_app_wait` | Shows the firmware's wait screen while the application works. `BRT_WAIT_PERCENT` adds a percentage and `BRT_WAIT_STEP` a step. Update the message with `bread_app_set_wait`, the percentage with `bread_app_progress` and the step with `bread_app_step`. Pop it when the work is done. Exit closes it, which the application may treat as cancelling. |
| `bread_app_push_surface` | Pushes a screen that the application draws with `bread_app_present` and takes keys for. Widget and surface applications can both push one. Its flags are those of `bread_app_surface`. |

`bread_app_toast` shows a notification over whatever is current, even while the
application is in the background. `bread_app_speak` speaks from any screen while
the application is in the foreground.

The firmware translates any label that is one of its message ids into the
reader's language. `app.h` names the general-purpose ones as `BREAD_TEXT_*`,
such as `BREAD_TEXT_OK`, `BREAD_TEXT_CANCEL`, `BREAD_TEXT_PLEASE_WAIT` and
`BREAD_TEXT_COMPLETED`. `bread_app_translate` returns their text.

## Building

Applications are cross-compiled for ARM hard float and must use only glibc
symbols up to 2.26 (see
[Native runtime](https://github.com/LibreBraille/cellshock/blob/main/docs/building.md#native-runtime)).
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
| `service` | The D-Bus service the application owns, `com.humanware.app.<service>`. Baker delivers focus and file paths to it. It also names the generated files. | `[a-z][a-z0-9_]`, at most 48 characters, unique. The program passes the full name to `bread_app_open`. Without `menu`, only the D-Bus policy is generated. |
| `extensions` | File types the application opens from the file manager. The file manager lists these files and launches the application with the file's path. | Optional. `\|`-separated, such as `.md\|.org`. Each is `.` and 1-15 characters from `a-z0-9_+-`, compared case-insensitively. At most 32. |
| `extensions_mode` | Decides what happens when a stock application already opens the type. `fallback` leaves those types to the stock application; `override` takes them. | Optional, `fallback` by default. Requires `extensions`. |

`menu` and `extensions` are independent, so an application can have a menu
item, file types, or both. The example above has both, so it can be started from
the menu and from a `.md` or `.org` file.

An unknown key, a repeated key or any invalid value rejects the whole file.
Check one with `/bin/sh /opt/lib/bread-menuext/bread-menu check FILE`.

`bread-menu` generates these files from `menu` and `service`. `<dash>` is the
service name with `_` replaced by `-`.

| File | Contents |
| --- | --- |
| `/usr/bin/bread-<dash>` | Launcher that runs `exec`, with the activity number in `BREAD_ACTIVITY`, `com.humanware.app.<service>` in `BREAD_SERVICE` and `name` in `BREAD_APP_NAME` (the last two from bread-menuext 0.3-2), as Baker's own launches by activity number do. |
| `/mnt/profile/appsConfigs/<service>.xml` | Activity configuration naming the launcher. |
| `/etc/dbus-1/system.d/<dash>.conf` | Lets the application own its service name. |
| `appmenu.xml` and `userprofile/appmenu.xml` | One row before the clock in the reader's product. |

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
them in the application. Cellshock's
[file manager notes](https://github.com/LibreBraille/cellshock/blob/main/docs/research.md#file-manager)
describe the mechanism.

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
Cellshock's `packages/package-manager/package_app.py` and
`packages/braille-shell/package_app.py` build theirs with the shared
`archive()` helper.

- `Depends: bread-app-runtime (>= 0.3-1), bread-menuext (>= 0.2-1)`. SDK ABI 2
  starts at 0.3-1.
- Use `bread-app-runtime (>= 0.3-2)` if the application reads launch arguments
  with `bread_app_argument`.
- Use `bread-menuext (>= 0.3-1)` and `bread-app-runtime (>= 0.3-4)` for a
  registry file without `id`, an app_id other than `org.bread.app.<id>`, or activity 0.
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
