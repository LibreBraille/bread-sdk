"""ELF32 program-header reader for check-target-abi.py."""
import struct


def elf_info(data: bytes) -> dict:
    if len(data) < 52 or data[:7] != b'\x7fELF\x01\x01\x01':
        raise ValueError('Expected little-endian ELF32')
    header = struct.unpack_from('<HHIIIIIHHHHHH', data, 16)
    type_, machine, version, entry, phoff, shoff, flags, ehsize, phsize, phnum, *_ = header
    if machine != 40 or type_ not in (2, 3) or phsize != 32 or phnum > 128 or phoff + phnum*32 > len(data):
        raise ValueError('Invalid ARM ELF program headers')
    segments = [struct.unpack_from('<8I', data, phoff+i*32) for i in range(phnum)]
    for p in segments:
        if p[1] + p[4] > len(data):
            raise ValueError('Truncated ELF segment')
    info = {'needed': [], 'interpreter': None, 'flags': flags, 'machine': machine}
    dynamic = []
    for p in segments:
        if p[0] == 3:
            info['interpreter'] = data[p[1]:p[1]+p[4]].rstrip(b'\0').decode('ascii')
        if p[0] == 2:
            for off in range(p[1], p[1]+p[4], 8):
                tag, value = struct.unpack_from('<II', data, off)
                if tag == 0:
                    break
                dynamic.append((tag, value))
    strings_va = next((v for t, v in dynamic if t == 5), None)
    string_size = next((v for t, v in dynamic if t == 10), None)
    needed = [v for t, v in dynamic if t == 1]
    if needed:
        if strings_va is None or string_size is None:
            raise ValueError('Missing dynamic string table')
        for p in segments:
            if p[0] == 1 and p[2] <= strings_va and strings_va + string_size <= p[2] + p[4]:
                string_offset = p[1] + strings_va - p[2]
                strings = data[string_offset:string_offset+string_size]
                break
        else:
            raise ValueError('Unmapped dynamic string table')
        for off in needed:
            end = strings.find(b'\0', off)
            if off >= len(strings) or end < off:
                raise ValueError('Invalid dynamic dependency name')
            info['needed'].append(strings[off:end].decode('ascii'))
    return info
