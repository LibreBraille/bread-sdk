# Bread SDK

The Bread SDK lets native applications run on Bread OS braille readers next to
the stock ones. It builds two Entware packages for the reader:

- `bread-app-runtime` is the application runtime. Applications link against
  `libbread-app.so` to reach the reader's display, keys, menus and widgets
  through `app.h`.
- `bread-menuext` is the menu extension. It adds a main-menu entry for each
  registered application, lets the file manager open their file types, and
  lets packages add switches and pages to the stock Settings app.

[Cellshock](https://github.com/LibreBraille/cellshock) bundles both packages in
its unlock image and installs them on the reader.

## Supported firmware

| Firmware | Build |
| --- | --- |
| Braille Reader 2.6.0 (HumanWare and APH readers) | 5120 |
| NLS eReader 3.0.1 | 3486 |
| NLS eReader 3.1.0 | 4432 |

On other firmware the runtime refuses to open, and the menu extension leaves
the stock menu in place. Both rely on the boot coordinator that a Cellshock
unlock installs in `/usr/lib/bread-boot`.

## What gets installed

`bread-app-runtime`:

| Path | Contents |
| --- | --- |
| `/opt/lib/bread-app-runtime/libbread-app.so` | Runtime library. |
| `/opt/bin/bread-app-run` | Launcher. Checks the boot coordinator before it starts an application. |

`bread-menuext`:

| Path | Contents |
| --- | --- |
| `/opt/lib/bread-menuext/bread-menuext.so` | Preload library for Baker, appmenu and the file manager. |
| `/opt/lib/bread-menuext/bread-settings.so` | Settings host, preloaded into SystemSettings ([Extending Settings](docs/settings.md)). |
| `/opt/lib/bread-menuext/boot-hook` | Starts Baker, appmenu, the file manager and Settings with their preloads at boot. |
| `/opt/lib/bread-menuext/bread-menu` | Generates menu entries from registry files. |
| `/etc/init.d/S61bread-menuext` | Starts the boot hook. |

Both packages need a reboot after installation.

## Using the runtime

Applications include [`runtime/source/app.h`](runtime/source/app.h), link with
`-lbread-app`, and install a registry file in `/opt/etc/bread-menu/apps.d/`
to get a menu entry. [Developing applications](docs/app-development.md)
covers the API, the registry file format, building and packaging.

Rust applications can use the bindings in
[bread-sys](https://github.com/LibreBraille/bread-sys),
[bread-app](https://github.com/LibreBraille/bread-app) and
[bread-ui](https://github.com/LibreBraille/bread-ui).

## Building

The build needs `arm-linux-gnueabihf-gcc`, `arm-linux-gnueabihf-g++`, `make`
and Python 3. Debian's `crossbuild-essential-armhf` package
provides the toolchain.

```sh
make            # dist/libbread-app.so, dist/bread-menuext.so and both ipks
make test       # builds, then runs the tests
make clean
```

With the same toolchain, the build reproduces Cellshock's libraries and
package contents byte for byte.

The packages carry no firmware targets. Cellshock adds a `preinst` guard and a
`Bread-Targets` field to `bread-menuext` for the firmware its feeds support.

## Tests

`make test` runs every test in `tests/`. The host tests compile parts of the
runtime and menu extension with the host `gcc` and `g++` and skip when a
compiler is missing. Some run under AddressSanitizer and UBSan when the host
`gcc` supports them. `test_menu_sync.py` also runs under `bash --posix` and
BusyBox `sh` when they are installed.

`tests/test_runtime_profiles.py` checks the firmware profiles against real
firmware libraries. It skips unless `BREAD_FIRMWARE_LIBS` names a directory
with `nls301/`, `br26/` and `nls31/` subdirectories, each holding that build's
`libBreadCommon.so` and stock `libBaseApp.so`. `CELLSHOCK_FIRMWARE_LIBS` also
works.

## Layout

| Directory | Contents |
| --- | --- |
| `runtime/` | Runtime sources, launcher and package script. |
| `menuext/` | Menu extension sources, boot hook, `bread-menu` and package script. |
| `build/` | Build helpers: glibc compatibility shims, firmware import stubs and the ELF ABI checker. |
| `third_party/dbus-armhf-headers/` | Debian's armhf D-Bus headers, used to build the runtime. |
| `tests/` | Tests and their fixtures. |
| `docs/` | Application developer guide and firmware internals. |

## License

MIT, in [LICENSE](LICENSE). The D-Bus headers in `third_party/` keep their own
licenses, listed in
[`third_party/dbus-armhf-headers/copyright`](third_party/dbus-armhf-headers/copyright).
