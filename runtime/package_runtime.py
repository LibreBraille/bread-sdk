"""Build the standalone shared Bread app runtime Entware package."""
import argparse
import gzip
import io
import os
from pathlib import Path, PurePosixPath
import struct
import tarfile
import tempfile

BASE = Path(__file__).resolve().parent
VERSION = '0.4-4'
ARCHITECTURE = 'armv7-3.2'


def archive(files):
    """Deterministic gzip/tar with explicit parent directories and user/group IDs."""
    names = [PurePosixPath(name) for name in files]
    if any(name.is_absolute() or '..' in name.parts or str(name) == '.' for name in names):
        raise ValueError('Archive members must have relative payload paths')
    directories = {parent for name in names for parent in name.parents if str(parent) != '.'}
    raw = io.BytesIO()
    with tarfile.open(fileobj=raw, mode='w', format=tarfile.GNU_FORMAT) as tar:
        for directory in sorted(directories):
            info = tarfile.TarInfo('./' + str(directory) + '/')
            info.type, info.mode = tarfile.DIRTYPE, 0o755
            info.mtime = info.uid = info.gid = 0
            info.uname = info.gname = ''
            tar.addfile(info)
        for name, (data, mode) in sorted(files.items()):
            info = tarfile.TarInfo('./' + str(PurePosixPath(name)))
            info.size, info.mode = len(data), mode
            info.mtime = info.uid = info.gid = 0
            info.uname = info.gname = ''
            tar.addfile(info, io.BytesIO(data))
    compressed = io.BytesIO()
    with gzip.GzipFile(fileobj=compressed, filename='', mode='wb', mtime=0,
                       compresslevel=9) as stream:
        stream.write(raw.getvalue())
    return compressed.getvalue()


def build_ipk(library, output):
    """Package the already-built ARM EABI hard-float shared library."""
    library, output = Path(library), Path(output)
    binary = library.read_bytes()
    if (len(binary) < 52 or binary[:7] != b'\x7fELF\x01\x01\x01' or
            struct.unpack_from('<HH', binary, 16) != (3, 40) or
            not struct.unpack_from('<I', binary, 36)[0] & 0x400):
        raise ValueError('libbread-app.so must be an ARM ELF32 little-endian hard-float shared library')
    files = {
        'opt/lib/bread-app-runtime/libbread-app.so': (binary, 0o755),
        'opt/bin/bread-app-run': ((BASE / 'source/bread-app-run').read_bytes().replace(b'\r\n', b'\n'), 0o755),
    }
    control = f'''Package: bread-app-runtime
Version: {VERSION}
Architecture: {ARCHITECTURE}
Section: libs
Reboot-Required: yes
Priority: optional
Maintainer: Braille unlocker contributors
Description: Shared native Bread application framework and generic launcher.
Installed-Size: {sum(len(data) for data, _ in files.values())}
'''.encode()
    package = archive({
        'debian-binary': (b'2.0\n', 0o644),
        'control.tar.gz': (archive({'control': (control, 0o644)}), 0o644),
        'data.tar.gz': (archive(files), 0o644),
    })
    output.parent.mkdir(parents=True, exist_ok=True)
    temporary = None
    try:
        with tempfile.NamedTemporaryFile(prefix='.' + output.name + '.', dir=output.parent,
                                         delete=False) as stream:
            temporary = Path(stream.name)
            stream.write(package)
            stream.flush()
            os.fsync(stream.fileno())
        temporary.replace(output)
    finally:
        if temporary is not None and temporary.exists():
            temporary.unlink()
    return output


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--library', type=Path, default=BASE / 'bin/libbread-app.so')
    parser.add_argument('--output', type=Path,
                        default=BASE / f'dist/bread-app-runtime_{VERSION}_{ARCHITECTURE}.ipk')
    args = parser.parse_args()
    print(build_ipk(args.library, args.output))
