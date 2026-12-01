# Extending Settings

`bread-menuext` includes a Settings host, `/opt/lib/bread-menuext/bread-settings.so`.
At boot, the boot hook starts the stock `SystemSettings` program with the host
preloaded, but only when `SystemSettings` is one of the pinned builds (NLS eReader
3.0.1 and 3.1.0, Braille Reader 2.6.0). Inside the program, the host checks the
executable, `libBaseApp.so` and `libhwcommon.so` against the same pins before it
does anything. On any other firmware Settings stays stock.

Packages extend Settings in two ways:

- A **toggle entry** adds an on/off switch. It is one small file and needs no code.
- A **plugin** is a shared library that builds its own Settings pages with the
  firmware's toolkit. The Speech page of `enhanced-speech-settings` is a plugin.

Both are registration files in a `settings.d` directory:

| Directory | Written by |
| --- | --- |
| `/etc/bread-menu/settings.d/` | The unlock (Cellshock). An entry here hides an entry of the same name in `/opt`. |
| `/opt/etc/bread-menu/settings.d/` | Packages. |

Both directories must be owned by root and not writable by group or others,
and must not be symbolic links; otherwise the whole directory is ignored.

A registration file:

- is named `NAME.conf`: at most 64 characters in all, starting with a lowercase
  letter or digit, then lowercase letters, digits, `-`, `_` and `.`;
- is a regular file, not a symbolic link, owned by root and not writable by group or others;
- is at most 4 KB of `key=value` lines. Blank lines and lines starting with `#` are ignored,
  and each key may appear once. Unknown keys make the entry invalid.

Each directory is read in name order, up to 64 entries in all. A file that
breaks these rules is ignored and logged to syslog (`bread-settings:`, with the
reason); an invalid `/etc` entry still hides the `/opt` entry of the same name.
Settings reads the files each time it starts, so a package's entry appears the
next time Settings opens. Packages that install or remove one should still mark
a reboot as required, because Settings may already be running.

## Toggle entries

```
type=toggle
page=developer options
label=ssh
status=/usr/sbin/ssh-control status
toggle=/usr/sbin/ssh-control toggle
```

| Key | Required | Meaning |
| --- | --- | --- |
| `type` | yes | `toggle` |
| `page` | yes | The Settings page the switch is on. Every page named by an entry becomes one row at the end of the Settings main list, above Close, which stays last; entries with the same `page` share it. |
| `label` | yes | The switch's label. |
| `status` | yes | Command that reports the state: exit status 0 means on, 3 means off. Anything else means the state is unknown: the switch shows off. |
| `toggle` | one of | Command that flips the state. |
| `on`, `off` | one of | Commands that switch on and off. Give both, or `toggle` alone. |
| `on_label`, `off_label` | no | Value labels. Default `Mess_On` and `Mess_Off`, the firmware's own on and off. |

Labels are printable text of at most 64 bytes. A label that is a firmware message id
(such as `Mess_On`) is shown in the reader's language, as the stock pages are. On a page, switches follow the
order of their file names; pages follow the first entry that names them.

Commands:

- start with an absolute path and are split on single spaces into at most 16
  arguments, 400 bytes in all; they never run through a shell. Allowed
  characters are letters, digits and `_ . / = : + , @ % -`;
- name a program that is a regular executable file, owned by root and not
  writable by group or others, in a directory with the same ownership rules
  (symbolic links to such a program are followed);
- run as root, from the Settings program, in `/`, with standard input and
  output on `/dev/null`, `PATH=/usr/sbin:/usr/bin:/sbin:/bin:/opt/sbin:/opt/bin`
  and nothing else in the environment. No other file Settings has open is
  passed on, and signals start with their default handling;
- have 5 seconds to report status and 20 seconds to make a change. A command
  that runs longer is killed with its process group. Once a command has exited,
  anything it started is left alone, even if it still holds standard error.

Settings waits for the commands, so they should be quick.

When the page opens, the host runs every `status` command and sets the switches.
When the user changes a switch, the host:

1. with `toggle`, runs `status` first: if the state already matches it skips
   the change, and if the state is unknown it does not run `toggle`, which
   could flip it the wrong way;
2. runs `toggle`, or `on` or `off`;
3. runs `status` again and shows the state it reports.

If the change fails or the state did not change, the switch shows the state
`status` reports and Settings shows its error, with its sound: the first line
the failing command wrote to standard error, or the firmware's own error
message when it wrote none.

Because entry commands run as root, the ownership and permission rules above
are what keeps other users from adding commands.

## Plugins

```
type=plugin
library=/opt/lib/PACKAGE/NAME.so
```

The library must be under `/opt/lib/` or `/usr/lib/` and end in `.so`; the
entry has only these two keys. The library and every directory from `/opt/lib`
or `/usr/lib` down to it must be owned by root and not writable by group or
others (symbolic links are followed, and the directories they lead to are
checked too). The host loads the file it checked, once per Settings process,
and calls

```c
const struct bread_settings_plugin *bread_settings_init(unsigned abi, int profile);
```

from [`menuext/source/bread-settings.h`](../menuext/source/bread-settings.h).
`profile` says which pinned firmware is running (`BREAD_SETTINGS_NLS`,
`BREAD_SETTINGS_NLS31` or `BREAD_SETTINGS_BRAILLE`); a plugin can rely on it
instead of checking the firmware again. It returns its event table, or `NULL`
to stay out of this process. The table's `size` lets callbacks be added later:
the host accepts tables at least as large as ABI 1's and ignores fields it does
not know.

The host is the only library that interposes the Settings toolkit. It tells
each plugin about the calls a plugin would otherwise have to interpose:

| Event | When |
| --- | --- |
| `container_created(page, title, app, parent)` | After a `Container` is constructed. The root page has no parent and the title `Setting container`. On NLS 3.1 the host passes the HWLabel's text. |
| `prompt_added(page)` | After any `Container::addPrompt` overload. |
| `container_cleared(page)` | Before `Container::clear`. |
| `container_destroyed(page)` | Before a `Container` destructor. |
| `show(app, page)` | Before `BaseApp::setCurrentContainer` (either overload). Return nonzero to show something else instead; the host then skips the native call. |

Events cover every `Container` in the process, including pages the host and
other plugins build, so a plugin ignores pages it does not know. Pointers are
valid for the call only. Callbacks run on the toolkit thread with the host's
lock held. A plugin calls the toolkit through its own lookups
(`dlopen("libBaseApp.so", RTLD_NOLOAD)` and `dlsym`), which do not re-enter the
host, and it owns only the objects it creates.

## Finding pages on new firmware

When `/opt/etc/bread-menu/settings-debug` exists, the host appends every page
Settings creates and shows, with its title and parent, to
`/run/bread-menuext/settings.trace`. This is how a new firmware's pages are
found; remove the marker afterwards.

## Turning it off

The Settings host does not start when `/opt/etc/bread-menu/disable` exists, the
same switch that turns off the rest of the menu extension. Removing all
registration files leaves Settings with its stock rows. `boot-hook stop`
unwraps `SystemSettings` along with the other programs.
