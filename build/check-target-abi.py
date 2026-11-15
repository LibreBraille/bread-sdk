"""Inspect and enforce the development-tools ABI without a host readelf dependency."""
import importlib.util
import json
from pathlib import Path
import re
import struct
import sys

ROOT = Path(__file__).resolve().parents[1]


def check_versions(output):
    for name in set(re.findall(r'GLIBC_[A-Za-z0-9_.]+', output)):
        suffix = name.removeprefix('GLIBC_')
        if not re.fullmatch(r'\d+(?:\.\d+)+', suffix) or tuple(map(int, suffix.split('.'))) > (2, 26):
            raise ValueError(f'target requires unsupported symbol version {name}')


def inspect_abi(data):
    if len(data) < 18 or struct.unpack_from('<H', data, 16)[0] not in (2, 3):
        raise ValueError('Unsupported ELF type; expected ET_EXEC or ET_DYN')
    spec = importlib.util.spec_from_file_location('native_abi_elf', ROOT / 'build/image_builder.py')
    elf = importlib.util.module_from_spec(spec)
    sys.modules[spec.name] = elf
    spec.loader.exec_module(elf)
    info = elf.elf_info(data)
    if not info['flags'] & 0x400 or info['flags'] & 0x200:
        raise ValueError('Target requires the ARM hard-float ABI')
    phoff = struct.unpack_from('<I', data, 28)[0]
    phnum = struct.unpack_from('<H', data, 44)[0]
    segments = [struct.unpack_from('<8I', data, phoff + i * 32) for i in range(phnum)]

    def mapped(address, size):
        for p in segments:
            if p[0] == 1 and p[2] <= address and address + size <= p[2] + p[4]:
                offset = p[1] + address - p[2]
                if offset + size <= len(data):
                    return offset
        raise ValueError('Unmapped ELF version information')

    dynamic = {}
    for p in segments:
        if p[0] != 2:
            continue
        if p[4] % 8:
            raise ValueError('Invalid ELF version dynamic table')
        for off in range(p[1], p[1] + p[4], 8):
            tag, value = struct.unpack_from('<II', data, off)
            if tag == 0:
                break
            if tag in (5, 6, 10, 14, 15, 29, 0x6ffffff0, 0x6ffffffe, 0x6fffffff):
                if tag in dynamic:
                    raise ValueError('Duplicate ELF version dynamic tag')
                dynamic[tag] = value
    versions, providers, version_indices = set(), {}, {}
    strings = b''
    if 5 in dynamic and 10 in dynamic:
        offset = mapped(dynamic[5], dynamic[10])
        strings = data[offset:offset + dynamic[10]]

    def string_at(index):
        end = strings.find(b'\0', index)
        if index >= len(strings) or end <= index:
            raise ValueError('Invalid ELF version/dynamic string')
        try:
            return strings[index:end].decode('ascii')
        except UnicodeDecodeError as error:
            raise ValueError('Invalid ELF version/dynamic string') from error

    if 0x6ffffffe in dynamic or 0x6fffffff in dynamic:
        if not {5, 10, 0x6ffffffe, 0x6fffffff} <= dynamic.keys():
            raise ValueError('Incomplete ELF version information')
        address, count = dynamic[0x6ffffffe], dynamic[0x6fffffff]
        if count < 1 or count > 128:
            raise ValueError('Invalid ELF version need count')
        for index in range(count):
            offset = mapped(address, 16)
            version, aux_count, file_name, aux, next_need = struct.unpack_from('<HHIII', data, offset)
            if version != 1 or not 1 <= aux_count <= 4096 or aux < 16:
                raise ValueError('Invalid ELF version need record')
            provider = string_at(file_name)
            if provider in providers:
                raise ValueError('Duplicate ELF version provider')
            providers[provider] = set()
            aux_address = address + aux
            for aux_index in range(aux_count):
                aux_offset = mapped(aux_address, 16)
                _, _, version_index, name, next_aux = struct.unpack_from('<IHHII', data, aux_offset)
                value = string_at(name)
                versions.add(value)
                providers[provider].add(value)
                version_indices[version_index & 0x7fff] = (provider, value)
                if aux_index + 1 < aux_count:
                    if next_aux < 16:
                        raise ValueError('Invalid ELF version auxiliary chain')
                    aux_address += next_aux
                elif next_aux:
                    raise ValueError('Invalid ELF version auxiliary terminator')
            if index + 1 < count:
                if next_need < 16:
                    raise ValueError('Invalid ELF version need chain')
                address += next_need
            elif next_need:
                raise ValueError('Invalid ELF version need terminator')
    # A GLIBC version number does not identify its provider. Modern libc
    # exports historical libdl/libpthread versions too, which silently creates
    # imports that the older firmware cannot satisfy.
    imports = {}
    shoff = struct.unpack_from('<I', data, 32)[0]
    shentsize, shnum = struct.unpack_from('<HH', data, 46)
    if 6 in dynamic and (shentsize != 40 or not shnum or shoff + shnum * 40 > len(data)):
        raise ValueError('Missing ELF symbol table evidence')
    symbol_table_found = False
    for index in range(shnum):
        section = struct.unpack_from('<10I', data, shoff + index * 40)
        if section[1] != 11:
            continue
        if symbol_table_found or section[3] != dynamic.get(6):
            raise ValueError('Inconsistent ELF dynamic symbol table')
        symbol_table_found = True
        offset, size, entry_size = section[4], section[5], section[9]
        if entry_size != 16 or size % 16 or offset + size > len(data):
            raise ValueError('Invalid ELF dynamic symbol table')
        for symbol_index in range(size // 16):
            name, _, _, _, _, defined = struct.unpack_from('<IIIBBH', data, offset + symbol_index * 16)
            if not name or defined:
                continue
            symbol = string_at(name)
            version_index = (struct.unpack_from('<H', data, mapped(dynamic[0x6ffffff0] + symbol_index * 2, 2))[0] & 0x7fff) if 0x6ffffff0 in dynamic else 0
            provider, value = version_indices.get(version_index, (None, None))
            imports[symbol] = {'provider': provider, 'version': value}
            expected = 'libdl.so.2' if symbol in ('dlopen', 'dlclose', 'dlsym', 'dlerror', 'dladdr') else 'libpthread.so.0' if symbol.startswith('pthread_') else None
            if expected and provider != expected:
                raise ValueError(f'{symbol} must import from {expected}, observed {provider}')
    if 6 in dynamic and not symbol_table_found:
        raise ValueError('Missing ELF dynamic symbol table')
    return {'interpreter': info['interpreter'], 'needed': sorted(info['needed']), 'versions': sorted(versions),
            'symbol_imports': imports,
            'elf_type': 'ET_DYN' if struct.unpack_from('<H', data, 16)[0] == 3 else 'ET_EXEC',
            'soname': string_at(dynamic[14]) if 14 in dynamic else None,
            'rpath': string_at(dynamic[15]) if 15 in dynamic else None,
            'runpath': string_at(dynamic[29]) if 29 in dynamic else None,
            'version_needs': {name: sorted(values) for name, values in sorted(providers.items())}}


def validate_abi(record, policy='legacy'):
    if policy not in ('legacy', 'consumer', 'library'):
        raise ValueError('Unknown target ABI policy')
    if policy == 'library' and record.get('interpreter') is not None:
        raise ValueError('Shared runtime must not have a target interpreter')
    if policy != 'library' and record.get('interpreter') != '/lib/ld-linux-armhf.so.3':
        raise ValueError('Unsupported target interpreter; expected /lib/ld-linux-armhf.so.3')
    dependencies = {'legacy': ['libc.so.6', 'libdl.so.2'],
                    'consumer': ['libbread-app.so', 'libc.so.6', 'libdl.so.2'],
                    # General-dynamic TLS imports __tls_get_addr@GLIBC_2.4
                    # from the target loader, without adding PT_INTERP.
                    # Old libstdc++ resolves its weak thread probe at process
                    # startup. dlopening the native framework's libpthread later
                    # cannot repair that GOT entry. Modern -pthread alone adds
                    # no dependency because newer glibc merged libpthread.
                    'library': ['ld-linux-armhf.so.3', 'libc.so.6', 'libdl.so.2', 'libgcc_s.so.1', 'libpthread.so.0', 'libstdc++.so.6']}
    if sorted(record.get('needed', [])) != dependencies[policy]:
        raise ValueError('Unsupported target dynamic libraries for ' + policy)
    if policy != 'legacy':
        if (record.get('elf_type') != ('ET_DYN' if policy == 'library' else 'ET_EXEC') or
                record.get('soname') != ('libbread-app.so' if policy == 'library' else None) or
                record.get('runpath') != '/opt/lib/bread-app-runtime' or
                record.get('rpath') is not None):
            raise ValueError('Unsupported target ELF type/SONAME/RUNPATH/RPATH for ' + policy)
    versions = record.get('versions', [])
    floors = {'GLIBC': None}
    if policy == 'library':
        floors.update(GLIBCXX=(3, 4, 21), CXXABI=(1, 3, 9), GCC=(4, 3, 0))
    if not versions:
        raise ValueError('Missing or unsupported target symbol versions')
    for name in versions:
        match = re.fullmatch(r'(GLIBC|GLIBCXX|CXXABI|GCC)_(\d+(?:\.\d+)+)', name) if isinstance(name, str) else None
        if (not match or match[1] not in floors or
                (floors[match[1]] is not None and tuple(map(int, match[2].split('.'))) > floors[match[1]])):
            raise ValueError(f'target requires unsupported symbol version {name}')
    check_versions('\n'.join(versions))
    providers = record.get('version_needs')
    if policy == 'legacy' and providers is None:
        return
    if (not isinstance(providers, dict) or not providers or
            set(providers) - set(record['needed']) or
            any(not isinstance(values, list) or not values for values in providers.values()) or
            any(not isinstance(name, str) for values in providers.values() for name in values) or
            {name for values in providers.values() for name in values} != set(versions)):
        raise ValueError('Missing or inconsistent target version provider evidence')
    family_providers = {'GLIBC': {'libc.so.6', 'libdl.so.2', 'libpthread.so.0', 'ld-linux-armhf.so.3'},
                        'GLIBCXX': {'libstdc++.so.6'}, 'CXXABI': {'libstdc++.so.6'},
                        'GCC': {'libgcc_s.so.1'}}
    for provider, values in providers.items():
        for name in values:
            if provider not in family_providers[name.split('_', 1)[0]]:
                raise ValueError(f'Unsupported target version provider {provider} for {name}')


def main():
    import argparse
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--policy', choices=('legacy', 'consumer', 'library', 'providers'), default='legacy')
    parser.add_argument('files', nargs='+')
    args = parser.parse_args()
    for filename in args.files:
        record = inspect_abi(Path(filename).read_bytes())
        if args.policy != 'providers':
            validate_abi(record, policy=args.policy)
        print(f'{filename}: {json.dumps(record, sort_keys=True)}')


if __name__ == '__main__':
    main()
