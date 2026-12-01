# Firmware internals

How the runtime and menu extension work with the reader's firmware. These are
observations from Braille Reader 2.6 and NLS eReader 3.0.1 and 3.1.

## Menu launches

`baker` manages application launch and focus through its ActivityManager.
`appmenu` displays the launcher, while `libBaseApp` reads menu XML and resolves
application names to numeric IDs. Launching an app requires matching entries
in the compiled name-to-ID and ID-to-executable maps. Adding an XML item alone
can create a visible entry that launches nothing.

An unknown application name resolves to ID 0, the main menu, in NLS 3.1. The
older Braille Reader 2.6 fallback was ID 35; NLS 3.1 uses 35 for reboot.

`bread-menuext` adds application mappings to `baker` and `appmenu`. It injects
them before `appmenu` parses its menu, so the stock lookups resolve any
registered app_id. The runtime still requires exact firmware profiles and
library fingerprints.

A saved `userprofile/appmenu.xml` replaces the root `appmenu.xml`; the two are
not merged. Application definitions still come from the root `appsConfigs/`
directory. Check both locations when investigating menu changes.

## File manager

The stock `/usr/bin/filemanager` sends every "open file" action (Enter or the
context menu's Open) through one handler. It gets the application table from
`MainMenuAppsConfig::getDefaultAppsConfigs()` in `libBreadCommon`, the current
model key (such as `_NLSBR20` or `_HWBT20`) from `GetModelNameStringInternal()`,
and per-model extension lists from `AppConfig::get_extensions()`. It then
launches a hardcoded activity through
`DBusActivityMngrProxy::launchWithArgument()` with `content="<path>"`, quotes
included.

NLS 3.0.1 and 3.1 search only the book reader's list and launch ID 3.
Braille Reader 2.6 searches the editor (ID 1), book reader (ID 3) and notes
(ID 29) lists. These lists are compiled into the firmware; NLS has no editor
entry for its own model. Any other extension produces "No application for this
extension".

The file manager also reads `<extensions>` from every `appsConfigs/*.xml` at
startup, but never uses that list afterwards, so XML extensions have no effect.
NLS 3.1 caches each list on first use.

`bread-menuext` wraps the file manager only when its hash matches one of the
three inspected builds. It appends the extensions claimed in registry files to
the book reader's lists, then redirects the launch of those files to the
activity that claimed them. When registry files claim the same extension,
`override` beats `fallback`; otherwise the first file wins, in filename order
with `/opt/etc/bread-menu/apps.d` before `/etc/bread-menu/apps.d`.

## Launch arguments

Baker starts the application, if it is not already running, and then calls its
focus handler (`onResume`) with `content="<path>"`. The firmware's
`BaseApp::onResumeEvent` splits that into `key=value` items with
`ArgumentParser`, strips the quotes, and passes the result to the application's
`onFocusGetWithArgument`. If a native dialog was showing when the application
was relaunched, the argument arrives when that dialog returns to the
application. The runtime exposes it through `bread_app_argument`;
see [Opening files](app-development.md#opening-files).

## Native libraries

The firmware's glibc is 2.26, with `libdl` and `libpthread` as separate
libraries. Pinning an old symbol version alone is insufficient: modern glibc
also exports those versions from `libc`, which can produce a binary that fails
on the reader. `build/target-imports.py` generates import libraries that bind
loader and thread functions to the firmware's `libdl` and `libpthread`. They
are linker inputs only and never ship. `build/check-target-abi.py` checks
dependencies, loader, symbol versions and providers, and library search paths.

The menu boot hook checks the library with the firmware loader before wrapping
Baker or appmenu; loader errors leave stock startup intact.
