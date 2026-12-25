#!/usr/bin/env python3
"""make_exe.py dir: writes programs for the exe suite. All of a program's words
are made of its number and the word's place, see check_exe.py.
  one.exe      6 KB at 80010000h
  tail.exe     its header says 8 KB, the file has 6
  two.psf      the program of one.exe, compressed
  main.psf     8 KB at 80012000h, with libraries: base.psflib (16 KB at
               80010000h, some of which it overwrites) and extra.psflib (4 KB
               at 80018000h)
  bad*.psf     cut short, a loop of libraries, an empty program"""
import os
import struct
import sys
import zlib

out = sys.argv[1]


def exe(number, address, size, header_size=None):
    header = bytearray(2048)
    header[0:8] = b'PS-X EXE'
    struct.pack_into('<IIII', header, 0x10, address, 0, address, size if header_size is None else header_size)
    struct.pack_into('<II', header, 0x30, 0x801FFF00, 0)
    region = b'Sony Computer Entertainment Inc. for Europe area'
    header[0x4C:0x4C + len(region)] = region
    return bytes(header) + b''.join(struct.pack('<I', (number << 24) | i) for i in range(size // 4))


def psf(program, tags=''):
    data = zlib.compress(program)
    return b'PSF\x01' + struct.pack('<III', 4, len(data), zlib.crc32(data)) + b'\0' * 4 + data + (
        b'[TAG]' + tags.encode() if tags else b'')


def write(name, data):
    with open(os.path.join(out, name), 'wb') as f:
        f.write(data)


write('one.exe', exe(1, 0x80010000, 0x1800))
write('tail.exe', exe(1, 0x80010000, 0x1800, 0x2000))
write('two.psf', psf(exe(1, 0x80010000, 0x1800)))
write('main.psf', psf(exe(2, 0x80012000, 0x2000),
                      'title=A song\n_lib=base.psflib\n_lib2=extra.psflib\n_lib2=missing.psflib\n_region=60\n'))
write('base.psflib', psf(exe(3, 0x80010000, 0x4000)))
write('extra.psflib', psf(exe(4, 0x80018000, 0x1000)))
write('bad1.psf', psf(exe(1, 0x80010000, 0x1800))[:200])
write('bad2.psf', psf(exe(1, 0x80010000, 0x1800), '_lib=bad2.psf\n'))
write('bad3.psf', psf(b'PS-X EXE'))
write('bad4.psf', b'PSF\x01')
