#!/usr/bin/env python3
"""make_exe.py dir: writes programs for the exe suite. All of a program's words
are made of its number and the word's place, see check_exe.py; but for start.exe.
  one.exe      6 KB at 80010000h
  tail.exe     its header says 8 KB, the file has 6
  start.exe    runs: it has the BIOS set timer 1 to 312 lines and puts the
               timer's mode at 80018008h, writes C0FFEEh to 80018000h, and
               counts up after it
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


code = [0x3C04F200, 0x34840001,             # lui a0, F200h; ori a0, a0, 1 ; timer 1
        0x24050138, 0x24061000,             # li a1, 312; li a2, 1000h ; with interrupts
        0x240A00B0, 0x0140F809, 0x24090002, # li t2, B0h; jalr t2; li t1, 2 ; SetRCnt
        0x3C0B1F80, 0x8D6C1114,             # lui t3, 1F80h; lw t4, 1114h(t3)
        0x3C088001, 0x35088000,             # lui t0, 8001h; ori t0, t0, 8000h
        0x3C0900C0, 0x3529FFEE, 0xAD090000, # lui t1, C0h; ori t1, t1, FFEEh; sw t1, 0(t0)
        0xAD0C0008,                         # sw t4, 8(t0)
        0x254A0001, 0x1000FFFE, 0xAD0A0004] # addiu t2, t2, 1; b -8; sw t2, 4(t0)
write('start.exe', exe(0, 0x80010000, 0)[:0x1C] + struct.pack('<I', 2048) + exe(0, 0x80010000, 0)[0x20:] +
      b''.join(struct.pack('<I', i) for i in code).ljust(2048, b'\0'))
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
