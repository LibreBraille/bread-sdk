"""Build the shared menu-extension package."""
import argparse
import gzip
import io
from pathlib import Path, PurePosixPath
import tarfile

BASE = Path(__file__).resolve().parent
VERSION = '0.2-2'
INIT = b'''#!/bin/sh
# Bread menu extension: managed startup dispatcher.
[ -f /opt/lib/bread-menuext/boot-hook ] || exit 0
exec /bin/sh /opt/lib/bread-menuext/boot-hook "$@"
'''


def archive(files):
    output = io.BytesIO()
    with tarfile.open(fileobj=output, mode='w', format=tarfile.GNU_FORMAT) as tar:
        directories = {p for name in files for p in PurePosixPath(name).parents if str(p) != '.'}
        for directory in sorted(directories):
            info = tarfile.TarInfo('./' + str(directory) + '/')
            info.type, info.mode = tarfile.DIRTYPE, 0o755
            tar.addfile(info)
        for name, (data, mode) in sorted(files.items()):
            info = tarfile.TarInfo('./' + name)
            info.size, info.mode = len(data), mode
            tar.addfile(info, io.BytesIO(data))
    return gzip.compress(output.getvalue(), compresslevel=9, mtime=0)


def payload_files(library):
    prefix = 'opt/lib/bread-menuext/'
    files = {
        prefix + 'bread-menuext.so': (Path(library).read_bytes(), 0o755),
        prefix + 'boot-hook': ((BASE / 'package/boot-hook').read_bytes().replace(b'\r\n', b'\n'), 0o755),
        prefix + 'bread-menu': ((BASE / 'package/bread-menu').read_bytes().replace(b'\r\n', b'\n'), 0o755),
        'etc/init.d/S61bread-menuext': (INIT, 0o755),
    }
    for directory in sorted((BASE / 'package/patches').iterdir()):
        manifest = (directory / 'manifest').read_text()
        files[prefix + 'patches/' + directory.name + '/manifest'] = (manifest.encode(), 0o644)
        for line in manifest.splitlines():
            if not line or line.startswith('#'):
                continue
            for patch in line.split()[5:]:
                name = patch.split(':', 1)[1]
                # Hex is the source representation of our ARM instructions.
                data = bytes.fromhex((directory / (name + '.hex')).read_text())
                files[prefix + 'patches/' + directory.name + '/' + name] = (data, 0o644)
    return files


def build_ipk(library, output):
    files = payload_files(library)
    control = f'''Package: bread-menuext
Version: {VERSION}
Architecture: armv7-3.2
Section: libs
Priority: optional
Reboot-Required: yes
Maintainer: Braille unlocker contributors
Description: Shared Bread menu activity registry and guarded boot runtime.
Installed-Size: {sum(len(data) for data, _ in files.values())}
'''.encode()
    output = Path(output)
    output.parent.mkdir(parents=True, exist_ok=True)
    output.write_bytes(archive({
        'debian-binary': (b'2.0\n', 0o644),
        'control.tar.gz': (archive({'control': (control, 0o644)}), 0o644),
        'data.tar.gz': (archive(files), 0o644),
    }))
    return output


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--library', type=Path, default=BASE / 'bin/arm/bread-menuext.so')
    parser.add_argument('--output', type=Path, default=BASE / f'dist/bread-menuext_{VERSION}_armv7-3.2.ipk')
    args = parser.parse_args()
    print(build_ipk(args.library, args.output))
