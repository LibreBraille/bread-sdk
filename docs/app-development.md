# Developing applications

Native applications run on the reader alongside the stock ones. They show text
on the braille display, take keys from the reader's keyboard, appear in the main
menu, and can open files from the file manager. [Package
Manager](../packages/package-manager/) and [Braille
Shell](../packages/braille-shell/) are complete examples.

An application needs:

1. a program linked against the [native runtime](../runtime/bread-app-runtime/)
   (`libbread-app.so`);
2. a registry file that gives it a menu entry;
3. an Entware package that installs both.

The runtime supports commercial Braille Reader 2.6.0 build 5120 and NLS eReader
3.0.1 and 3.1.0. On other firmware, opening the runtime fails, so the
application cannot start.

## The runtime

Include [`app.h`](../runtime/bread-app-runtime/source/app.h) and link with
`-lbread-app`. The library is installed by the `bread-app-runtime` package in
`/opt/lib/bread-app-runtime`. Every call must come from the thread that opened
the application.

```c
#include "app.h"

int main(void) {
    if (bread_app_abi_version() != BREAD_APP_ABI_VERSION) return 3;
    int cells = bread_app_cells();                 /* 20 or 40 */
    BreadAppOptions options = {"notes", "com.humanware.app.notes", 1100, (size_t)cells};
    BreadApp *app = bread_app_open(&options);
    if (!app) { fprintf(stderr, "%s\n", bread_app_error()); return 3; }
    while (!stopping) {
        if (bread_app_surface(app, 100, BRT_CAN_BACK) < 0) break;
        BrtInput event;
        int ready = bread_app_poll(app, 20, &event);
        if (ready < 0) break;
        if (ready && event.kind == BRT_INPUT_STATE) { /* focus changed */ }
        if (ready && event.kind == BRT_INPUT_COMMAND && event.command == BRT_COMMAND_BACK)
            bread_app_home(app);
        BrtState state;
        if (!bread_app_state(app, &state) && state.focused && state.root_current) {
            BreadAppFrame frame = {.text = "hello", .percent = -1};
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
| `bread_app_open` | Registers the application under its activity number and D-Bus service name. Both must match its registry file. |
| `bread_app_surface` | Declares the current view and its input flags: `BRT_CAN_BACK`, `BRT_DISMISS_ANY`, `BRT_RAW_TERMINAL`, `BRT_EDITING`. |
| `bread_app_poll` | Waits up to the given milliseconds for one input. Returns 1 with an input, 0 on timeout, -1 on error. |
| `bread_app_state` | Reports whether the application is focused (`focused`) and showing its own screen rather than a native dialog (`root_current`). |
| `bread_app_present` | Shows a frame: text, optional speech text, cursor, and a busy or percent indicator. Present only while focused and `root_current`. |
| `bread_app_content_width` | Number of cells available for text, given the indicators. |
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

## Building

Applications are cross-compiled for ARM hard float and must use only glibc
symbols up to 2.26 (see [Native runtime](building.md#native-runtime)). Build
the way `build/build-development-tools.sh` builds Package Manager:

- `arm-linux-gnueabihf-gcc` with
  `-mcpu=cortex-a5 -mfpu=vfpv3-d16 -mfloat-abi=hard -fno-tree-vectorize`;
- `-Ldist/payload -lbread-app -Wl,--enable-new-dtags,-rpath,/opt/lib/bread-app-runtime`;
- the import libraries from `build/target-imports.py`, so `libdl` and
  `libpthread` symbols bind to the firmware's own libraries;
- `apps/compat/glibc-compat.c` for functions whose current glibc versions are
  too new.

`build/check-target-abi.py --policy consumer BINARY` rejects a program that
would fail to load on the reader.

## Menu registration

Install a registry file as `/opt/etc/bread-menu/apps.d/NAME.conf`. It must be a
regular file owned by root, writable only by its owner, and no larger than 4 KB.
For example:

```
id=1100
app_id=org.bread.menutest.1100
name=notes
exec=/opt/bin/bread-app-run /opt/lib/notes/notes --daemon
menu=notes
service=notes
extensions=.md|.org
```

| Key | What it does | Rules |
| --- | --- | --- |
| `id` | The application's activity number. Baker launches and focuses applications by this number, and the program passes the same number to `bread_app_open`. | 100 to 65535. 1000-1004 are taken (Development Tools, Package Manager, the openbread editors, Braille Shell). |
| `app_id` | The name the main menu uses for the activity. The menu finds the activity number from its trailing digits. | Exactly `org.bread.menutest.<id>` when `service` is set. Every `org.bread.` app_id must end in its `id`. |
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
| `/usr/bin/bread-<dash>` | Launcher that runs `exec`. |
| `/mnt/profile/appsConfigs/<service>.xml` | Activity configuration naming the launcher. |
| `/etc/dbus-1/system.d/<dash>.conf` | Lets the application own its service name. |
| `appmenu.xml` and `userprofile/appmenu.xml` | One row before the clock in the reader's product. |

A registry file with `service` and no `menu` gets the D-Bus policy and no menu
entry. Use it for an application that another application opens, the way
Development Tools starts Braille Shell and focuses its activity. It needs
`bread-menuext (>= 0.2-2)`.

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
them in the application. [File manager](research.md#file-manager) describes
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
change has no such key, and -1 on error. If the application is already
running, opening another file produces a new focus change with the new path.
Returning to the application from the menu or a native dialog carries no
argument. `bread_app_argument` needs `bread-app-runtime (>= 0.2-6)`.

## Packaging

Package the program and its registry file as an Entware ipk for `armv7-3.2`.
`packages/package-manager/package_app.py` and
`packages/braille-shell/package_app.py` build theirs with the shared
`archive()` helper.

- `Depends: bread-app-runtime, bread-menuext (>= 0.2-1)`. Use
  `bread-app-runtime (>= 0.2-6)` if the application reads launch arguments with
  `bread_app_argument`; otherwise the version the application needs. Use
  `bread-menuext (>= 0.2-2)` for a registry file with `service` and no `menu`.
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
