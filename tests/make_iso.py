#!/usr/bin/env python3
"""Writes a raw MODE2/2352 disc image and its cue sheet with an ISO 9660 file
system that holds SYSTEM.CNF and PSX.EXE.

usage: make_iso.py directory name license cnf [program]

license is U, J, E or - for the system area of a disc for America, Japan or
Europe, or without one. cnf is the text of SYSTEM.CNF, with \\n and the like,
or - for no such file. PSX.EXE is the program, or no program at all."""
import struct
import sys

SECTOR = 2048
LICENSE = {
    "U": b"          Licensed  by          Sony Computer Entertainment Amer  ica ",
    "J": b"          Licensed  by          Sony Computer Entertainment Inc.",
    "E": b"          Licensed  by          Sony Computer Entertainment Euro pe",
}


def both(value):
    return struct.pack("<I", value) + struct.pack(">I", value)


def record(name, lba, size, directory=False):
    data = struct.pack("<BB", 0, 0) + both(lba) + both(size) + bytes(7)
    data += bytes([2 if directory else 0, 0, 0]) + struct.pack("<H", 1) + struct.pack(">H", 1)
    data += bytes([len(name)]) + name
    if len(data) & 1:
        data += b"\0"
    return bytes([len(data)]) + data[1:]


def bcd(value):
    return ((value // 10) << 4) | (value % 10)


def main():
    directory, name, license_, cnf = sys.argv[1:5]
    sectors = [bytes(SECTOR)] * 200

    def put(lba, data):
        for i in range(0, max(len(data), 1), SECTOR):
            sectors[lba + i // SECTOR] = data[i:i + SECTOR].ljust(SECTOR, b"\0")

    if license_ != "-":
        put(4, LICENSE[license_])
    exe = bytes((i * 7 + 3) & 0xFF for i in range(5000))
    if len(sys.argv) > 5:
        with open(sys.argv[5], "rb") as f:
            exe = f.read()
    root = record(b"\0", 20, SECTOR, True) + record(b"\1", 20, SECTOR, True)
    root += record(b"PSX.EXE;1", 30, len(exe))
    if cnf != "-":
        text = cnf.encode().decode("unicode_escape").encode("latin-1")
        root += record(b"SYSTEM.CNF;1", 22, len(text))
        put(22, text)
    put(20, root)
    put(30, exe)
    pvd = bytearray(SECTOR)
    pvd[0:7] = b"\x01CD001\x01"
    pvd[80:88] = both(len(sectors))
    if len(sys.argv) > 5:
        # What the BIOS goes by: the path table has the one directory there is.
        table = struct.pack("<BBIH", 1, 0, 20, 1) + b"\0\0"
        put(18, table)
        pvd[8:40] = b"PLAYSTATION".ljust(32)
        pvd[120:124] = struct.pack("<H", 1) + struct.pack(">H", 1)
        pvd[124:128] = pvd[120:124]
        pvd[128:132] = struct.pack("<H", SECTOR) + struct.pack(">H", SECTOR)
        pvd[132:140] = both(len(table))
        pvd[140:144] = struct.pack("<I", 18)
    pvd[156:156 + 34] = record(b"\0", 20, SECTOR, True)
    put(16, bytes(pvd))

    with open("%s/%s.bin" % (directory, name), "wb") as f:
        for lba, data in enumerate(sectors):
            frame = lba + 150
            header = bytes([bcd(frame // 75 // 60), bcd(frame // 75 % 60), bcd(frame % 75), 2, 0, 0, 8, 0, 0, 0, 8, 0])
            f.write(b"\0" + b"\xff" * 10 + b"\0" + header + data + bytes(280))
    with open("%s/%s.cue" % (directory, name), "w") as f:
        f.write('FILE "%s.bin" BINARY\n  TRACK 01 MODE2/2352\n    INDEX 01 00:00:00\n' % name)


main()
