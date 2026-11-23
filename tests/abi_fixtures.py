"""A synthetic ARM ELF with chosen loader, dependencies and versions."""
import struct


class DynamicAbiEvidence:
    @staticmethod
    def binary(interpreter='/lib/ld-linux-armhf.so.3', needed=('libdl.so.2', 'libc.so.6'), versions=('GLIBC_2.4',)):
        data = bytearray(1024)
        data[:7] = b'\x7fELF\x01\x01\x01'
        struct.pack_into('<HHIIIIIHHHHHH', data, 16, 2, 40, 1, 0, 52, 0, 0x5000400, 52, 32, 3, 0, 0, 0)
        interp = interpreter.encode() + b'\0'
        data[160:160 + len(interp)] = interp
        strings = bytearray(b'\0')
        offsets = {}
        for value in (*needed, *versions):
            if value not in offsets:
                offsets[value] = len(strings)
                strings += value.encode() + b'\0'
        data[320:320 + len(strings)] = strings
        dynamic = [(5, 0x1000 + 320), (10, len(strings))]
        dynamic += [(1, offsets[value]) for value in needed]
        dynamic += [(0x6ffffffe, 0x1000 + 512), (0x6fffffff, 1), (0, 0)]
        for index, entry in enumerate(dynamic):
            struct.pack_into('<II', data, 224 + 8 * index, *entry)
        struct.pack_into('<HHIII', data, 512, 1, len(versions), offsets[needed[-1]], 16, 0)
        for index, value in enumerate(versions):
            struct.pack_into('<IHHII', data, 528 + index * 16, 0, 0, index + 2, offsets[value],
                             16 if index + 1 < len(versions) else 0)
        for index, segment in enumerate(((1, 0, 0x1000, 0, len(data), len(data), 5, 4),
                                         (3, 160, 0, 0, len(interp), len(interp), 4, 1),
                                         (2, 224, 0, 0, len(dynamic) * 8, len(dynamic) * 8, 4, 4))):
            struct.pack_into('<8I', data, 52 + index * 32, *segment)
        return bytes(data)
