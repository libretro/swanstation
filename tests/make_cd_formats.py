#!/usr/bin/env python3
"""make_cd_formats.py dir: writes one disc into dir in every format the core
reads, CHD only for sub-channels. The disc has a Mode 2 Form 1 data track of 200 sectors
holding an ISO 9660 volume (SYSTEM.CNF and an executable), and an audio track
of 100 sectors behind a pregap of 150 that is in the file.

  disc.bin, disc.cue   the reference
  disc.mds, disc.mdf   media descriptor
  disc.ecm             the data track, each sector as a raw run of 16 bytes
                       and one Mode 2 Form 1 sector, the last three raw
  disc.pbp             both tracks in deflated 16-sector blocks, one stored
  multi.pbp            the same disc twice behind a title image
  disc.m3u             disc.cue and disc.ecm
  patch1.ppf, patch2.ppf, patch3.ppf   versions 1 to 3, the same edits
  disc.sbi             one replaced sub-channel Q
  libcrypt.bin         ten minutes with nothing but a volume whose program has
                       the serial of a disc that is protected with LibCrypt
  marked.bin, .sbi     the same with one replaced sub-channel Q
  short.bin            the same, over before the ninth minute
  dated.bin            a serial that has two keys, with the date of the second
  marked.m3u           marked.bin alone
  unprotected.bin      a serial without a key
  raw.chd, cooked.chd, sub.mds, sub.mdf
                       that volume with the marks of a key recorded in the
                       sub-channel, in each way it is kept
  blank.chd, blank.mds, blank.mdf
                       the volume of libcrypt.bin with a sub-channel that is
                       all zeroes
  expect.txt           what the harness is to find"""
import os
import struct
import sys
import zlib

work = sys.argv[1]
SECTOR = 2352
DATA, PREGAP, AUDIO = 200, 150, 100

ecc_f = [((i << 1) ^ (0x11D if i & 0x80 else 0)) & 0xFF for i in range(256)]
ecc_b = [0] * 256
edc_t = [0] * 256
for i in range(256):
    ecc_b[i ^ ecc_f[i]] = i
    e = i
    for _ in range(8):
        e = (e >> 1) ^ (0xD8018001 if e & 1 else 0)
    edc_t[i] = e


def edc(data):
    e = 0
    for b in data:
        e = (e >> 8) ^ edc_t[(e ^ b) & 0xFF]
    return struct.pack('<I', e)


def ecc_block(src, major_count, minor_count, major_mult, minor_inc):
    size = major_count * minor_count
    out = bytearray(major_count * 2)
    for major in range(major_count):
        index = (major >> 1) * major_mult + (major & 1)
        a = b = 0
        for _ in range(minor_count):
            t = src[index]
            index += minor_inc
            if index >= size:
                index -= size
            a ^= t
            b ^= t
            a = ecc_f[a]
        a = ecc_b[ecc_f[a] ^ b]
        out[major] = a
        out[major + major_count] = a ^ b
    return out


def bcd(v):
    return ((v // 10) << 4) | (v % 10)


def msf(lba):
    return bytes((bcd(lba // 4500), bcd(lba // 75 % 60), bcd(lba % 75)))


def mode2_form1(lba, payload):
    s = bytearray(SECTOR)
    s[0:12] = b'\x00' + b'\xff' * 10 + b'\x00'
    s[16:24] = bytes((0, 0, 8, 0)) * 2
    s[24:24 + 2048] = payload
    s[0x818:0x81C] = edc(s[0x10:0x818])
    # P and Q are computed with the address zeroed, which it still is here.
    s[0x81C:0x81C + 172] = ecc_block(s[0xC:], 86, 24, 2, 86)
    s[0x8C8:0x8C8 + 104] = ecc_block(s[0xC:], 52, 43, 86, 88)
    s[12:16] = msf(lba + 150) + b'\x02'
    return bytes(s)


def both(v, fmt):
    return struct.pack('<' + fmt, v) + struct.pack('>' + fmt, v)


def dir_record(name, lba, length, flags):
    name = name if isinstance(name, bytes) else name.encode()
    rec = bytearray(33 + len(name) + (1 - len(name) % 2))
    rec[0] = len(rec)
    rec[2:10] = both(lba, 'I')
    rec[10:18] = both(length, 'I')
    rec[25] = flags
    rec[28:32] = both(1, 'H')
    rec[32] = len(name)
    rec[33:33 + len(name)] = name
    return bytes(rec)


def pattern(n, seed):
    return bytes(((i * 31 + seed * 17 + (i >> 8) * 7) & 0xFF) for i in range(n))


cnf = b'BOOT = cdrom:\\SLUS_000.01;1\r\nTCB = 4\r\nEVENT = 10\r\n'
exe = pattern(5000, 3)
payloads = [pattern(2048, lba) for lba in range(DATA)]
payloads[16] = (b'\x01CD001\x01\x00' + b'PLAYSTATION'.ljust(32) + b'TEST'.ljust(32)).ljust(156, b'\x00') + \
    dir_record(b'\x00', 18, 2048, 2) + bytes(2048 - 156 - 34)
payloads[17] = (b'\xffCD001\x01').ljust(2048, b'\x00')
root = dir_record(b'\x00', 18, 2048, 2) + dir_record(b'\x01', 18, 2048, 2) + \
    dir_record('SYSTEM.CNF;1', 20, len(cnf), 0) + dir_record('SLUS_000.01;1', 21, len(exe), 0)
payloads[18] = root.ljust(2048, b'\x00')
payloads[20] = cnf.ljust(2048, b'\x00')
for i in range(3):
    payloads[21 + i] = exe[i * 2048:(i + 1) * 2048].ljust(2048, b'\x00')

data_track = b''.join(mode2_form1(lba, payloads[lba]) for lba in range(DATA))
audio = pattern((PREGAP + AUDIO) * SECTOR, 99)
disc = data_track + audio


def put(name, content):
    with open(os.path.join(work, name), 'wb') as f:
        f.write(content)


put('disc.bin', disc)
put('disc.cue', ('FILE "disc.bin" BINARY\r\n  TRACK 01 MODE2/2352\r\n    INDEX 01 00:00:00\r\n'
                 '  TRACK 02 AUDIO\r\n    FLAGS DCP\r\n    INDEX 00 %02d:%02d:%02d\r\n    INDEX 01 %02d:%02d:%02d\r\n' %
                 (DATA // 4500, DATA // 75 % 60, DATA % 75,
                  (DATA + PREGAP) // 4500, (DATA + PREGAP) // 75 % 60, (DATA + PREGAP) % 75)).encode())

# Media descriptor: three session entries, then the two tracks.
mds = bytearray(0x58)
mds[0:16] = b'MEDIA DESCRIPTOR'
struct.pack_into('<I', mds, 0x50, 0x58)
session = bytearray(24)
struct.pack_into('<H', session, 14, 2)
struct.pack_into('<I', session, 20, 0x58 + 24)
entries = b''
extra_at = 0x58 + 24 + 5 * 80
extras = b''
for point in (0xA0, 0xA1, 0xA2):
    e = bytearray(80)
    e[4] = point
    entries += e
for number, kind, start, pregap, length, offset in (
        (1, 0xAA, 150, 150, DATA, 0),
        (2, 0xA9, 150 + DATA + PREGAP, PREGAP, AUDIO, DATA * SECTOR)):
    e = bytearray(80)
    e[0] = kind
    e[4] = bcd(number)
    e[9:12] = msf(start)
    struct.pack_into('<I', e, 12, extra_at + len(extras))
    struct.pack_into('<I', e, 40, offset)
    entries += e
    extras += struct.pack('<II', pregap, length)
put('disc.mds', bytes(mds) + bytes(session) + entries + extras)
put('disc.mdf', disc)


def ecm_run(kind, count):
    count -= 1
    out = bytearray()
    b = ((count & 0x1F) << 2) | kind
    count >>= 5
    while count:
        out.append(b | 0x80)
        b = count & 0x7F
        count >>= 7
    out.append(b)
    return bytes(out)


ecm = bytearray(b'ECM\x00')
for lba in range(DATA - 3):
    s = data_track[lba * SECTOR:(lba + 1) * SECTOR]
    ecm += ecm_run(0, 16) + s[:16] + ecm_run(2, 1) + s[0x14:0x818]
ecm += ecm_run(0, 3 * SECTOR) + data_track[(DATA - 3) * SECTOR:]
ecm += b'\xfc\xff\xff\xff\x3f' + bytes(4)
put('disc.ecm', bytes(ecm))


def sfo(title):
    items = ((b'BOOTABLE', 0x0404, struct.pack('<I', 1)), (b'CATEGORY', 0x0204, b'ME\x00\x00'),
             (b'TITLE', 0x0204, title.ljust(32, b'\x00')))
    keys = b''
    data = b''
    index = b''
    for key, kind, value in items:
        index += struct.pack('<HHIII', len(keys), kind, len(value), len(value), len(data))
        keys += key + b'\x00'
        data += value
    keys = keys.ljust((len(keys) + 3) & ~3, b'\x00')
    header = struct.pack('<4sIIII', b'\x00PSF', 0x101, 20 + len(index), 20 + len(index) + len(keys), len(items))
    return header + index + keys + data


def psiso(stored_block):
    blocks = [disc[i:i + 37632].ljust(37632, b'\x00') for i in range(0, len(disc), 37632)]
    table = bytearray(32256 * 32)
    body = b''
    for i, block in enumerate(blocks):
        comp = zlib.compressobj(9, zlib.DEFLATED, -15)
        packed = comp.compress(block) + comp.flush()
        if i == stored_block:
            packed = block
        struct.pack_into('<IH', table, i * 32, len(body), len(packed))
        body += packed
    toc = bytearray(102 * 10)

    def entry(i, kind, point, pregap, userdata):
        toc[i * 10:i * 10 + 10] = bytes((kind, 0, point)) + pregap + b'\x00' + userdata

    entry(0, 0x41, 0xA0, bytes(3), bytes((bcd(1), 0x20, 0)))
    entry(1, 0x01, 0xA1, bytes(3), bytes((bcd(2), 0, 0)))
    entry(2, 0x01, 0xA2, bytes(3), msf(DATA + PREGAP + AUDIO))
    entry(3, 0x41, bcd(1), msf(0), msf(150))
    entry(4, 0x01, bcd(2), msf(150 + DATA), msf(150 + DATA + PREGAP))
    iso_offset = 0x4000 + len(table)
    head = bytearray(0x4000)
    head[0:12] = b'PSISOIMG0000'
    head[0x800:0x800 + len(toc)] = toc
    struct.pack_into('<I', head, 0xBFC, iso_offset)
    return bytes(head) + bytes(table) + body


def pbp(title, psar):
    param = sfo(title)
    psar_at = 0x28 + len(param)
    offsets = [0x28] + [psar_at] * 7
    return struct.pack('<4sI8I', b'\x00PBP', 0x10000, *offsets) + param + psar


put('disc.pbp', pbp(b'Test Disc', psiso(1)))
one = psiso(-1)
title_image = bytearray(0x400)
title_image[0:16] = b'PSTITLEIMG000000'
struct.pack_into('<II', title_image, 0x200, 0x400, 0x400 + len(one))
put('multi.pbp', pbp(b'Two Discs', bytes(title_image) + one + one))

put('disc.m3u', b'# a comment\r\n\r\ndisc.cue\r\n  disc.ecm  \r\n')

# Edits of the data track: inside a sector, the same sector again, across two sectors, one byte,
# and one before all the others.
edits = ((30 * SECTOR + 100, pattern(40, 200)), (30 * SECTOR + 500, pattern(20, 202)),
         (41 * SECTOR - 10, pattern(30, 201)), (150 * SECTOR + 2351, b'\x5a'), (10 * SECTOR + 5, pattern(8, 203)))
desc = b'test patch'.ljust(50)
put('patch1.ppf', b'PPF10\x00' + desc + b''.join(struct.pack('<IB', o, len(d)) + d for o, d in edits))
put('patch2.ppf', b'PPF20\x01' + desc + struct.pack('<I', len(disc)) + disc[16 * SECTOR + 32:16 * SECTOR + 32 + 1024] +
    b''.join(struct.pack('<IB', o, len(d)) + d for o, d in edits))
put('patch3.ppf', b'PPF30\x02' + desc + bytes(4) + b''.join(struct.pack('<QB', o, len(d)) + d for o, d in edits))
patched = bytearray(data_track)
for o, d in edits:
    patched[o:o + len(d)] = d
put('patched.bin', bytes(patched))

# One replaced Q, for disc LBA 160 (00:02:10).
put('disc.sbi', b'SBI\x00' + bytes((0x00, 0x02, 0x10, 1)) + bytes((0x41, 0x01, 0x01, 0x00, 0x00, 0x10, 0x00, 0x00, 0x02, 0x11)))


def volume_sectors(serial, created=b'0' * 16):
    """The sectors of a volume that has nothing but the name of its program."""
    cnf = b'BOOT = cdrom:\\' + serial + b';1\r\n'
    pvd = bytearray(2048)
    pvd[0:7] = b'\x01CD001\x01'
    pvd[156:190] = dir_record(b'\x00', 18, 2048, 2)
    pvd[813:829] = created
    records = dir_record(b'\x00', 18, 2048, 2) + dir_record(b'\x01', 18, 2048, 2) + \
        dir_record('SYSTEM.CNF;1', 20, len(cnf), 0)
    return {lba: mode2_form1(lba, payload.ljust(2048, b'\x00'))
            for lba, payload in ((16, bytes(pvd)), (18, records), (20, cnf))}


def volume(name, serial, sectors, created=b'0' * 16):
    """A disc that is a hole in its file but for the volume."""
    with open(os.path.join(work, name), 'wb') as f:
        for lba, sector in volume_sectors(serial, created).items():
            f.seek(lba * SECTOR)
            f.write(sector)
        f.truncate(sectors * SECTOR)


volume('libcrypt.bin', b'SLES_012.26', 45000)
volume('marked.bin', b'SLES_012.26', 45000)
volume('short.bin', b'SLES_012.26', 40000)
volume('dated.bin', b'SCES_028.35', 45000, b'0000102410135900')
volume('unprotected.bin', b'SLES_000.00', 45000)
# A sector that is not marked by the key.
put('marked.sbi', b'SBI\x00' + bytes((0x03, 0x08, 0x05, 1)) + bytes((0x41, 0x01, 0x01, 0x03, 0x06, 0x05, 0x00, 0x03, 0x08, 0x04)))

put('marked.m3u', b'marked.bin\n')

# Where a LibCrypt disc can be marked, and the bits of a key.
places = ((14105, 42045), (14231, 42166), (14485, 42432), (14579, 42580), (14649, 42671), (14899, 42813),
          (15056, 43012), (15130, 43177), (15242, 43289), (15312, 43354), (15378, 43408), (15628, 43634),
          (15919, 43963), (16031, 44054), (16101, 44159), (16167, 44312))
KEY = 0x03E7


def q_of(position, marked):
    q = bytes((0x41, 1, 1)) + msf(position - 150) + b'\x00' + msf(position)
    crc = 0
    for b in q:
        crc ^= b << 8
        for _ in range(8):
            crc = ((crc << 1) ^ (0x1021 if crc & 0x8000 else 0)) & 0xFFFF
    return q + struct.pack('>H', crc ^ (0x0080 if marked else 0xFFFF))


def recorded():
    """The 12 bytes of Q of each sector there can be a mark on, by LBA."""
    out = {}
    for bit, pair in enumerate(places):
        for place in pair:
            for position in (place, place + 5):
                out[position - 150] = q_of(position, KEY >> (15 - bit) & 1)
    return out


def raw_subchannel(q):
    return bytes(((q[i >> 3] >> (7 - (i & 7))) & 1) << 6 for i in range(96))


def cooked_subchannel(q):
    return bytes(12) + q + bytes(72)


def frames(serial, subchannel):
    """What there is of a disc with room for a sub-channel, by LBA: the sector, then 96 bytes."""
    out = {lba: sector + bytes(96) for lba, sector in volume_sectors(serial).items()}
    if subchannel:
        for lba, q in recorded().items():
            out[lba] = bytes(SECTOR) + subchannel(q)
    return out


def write_chd(name, serial, subtype, subchannel):
    """Version 5, uncompressed. A hunk that is not in the map is zeroes."""
    unit = SECTOR + 96
    hunk = unit * 8
    count = 45000 // 8
    data = {}
    for lba, frame in frames(serial, subchannel).items():
        block = data.setdefault(lba // 8, bytearray(hunk))
        block[lba % 8 * unit:(lba % 8 + 1) * unit] = frame
    first = -(-(124 + 4 * count) // hunk)
    table = [0] * count
    for i, number in enumerate(sorted(data)):
        table[number] = first + i
    text = ('TRACK:1 TYPE:MODE2_RAW SUBTYPE:%s FRAMES:45000 PREGAP:0 PGTYPE:MODE1 PGSUB:NONE POSTGAP:0' %
            subtype).encode() + b'\x00'
    meta_at = (first + len(data)) * hunk
    head = struct.pack('>8sII4IQQQII', b'MComprHD', 124, 5, 0, 0, 0, 0, count * hunk, 124, meta_at, hunk, unit)
    head = head.ljust(124, b'\x00') + struct.pack('>%dI' % count, *table)
    put(name, head.ljust(first * hunk, b'\x00') + b''.join(bytes(data[n]) for n in sorted(data)) +
        struct.pack('>4sIQ', b'CHT2', (1 << 24) | len(text), 0) + text)


def write_mds(name, serial, subchannel):
    entry = bytearray(80)
    entry[0] = 0xAA
    entry[1] = 8
    entry[4] = 1
    entry[9:12] = msf(150)
    struct.pack_into('<I', entry, 12, 0x58 + 24 + 80)
    session = bytearray(24)
    struct.pack_into('<H', session, 14, 1)
    struct.pack_into('<I', session, 20, 0x58 + 24)
    put(name + '.mds', bytes(mds) + bytes(session) + bytes(entry) + struct.pack('<II', 150, 45000))
    with open(os.path.join(work, name + '.mdf'), 'wb') as f:
        for lba, frame in frames(serial, subchannel).items():
            f.seek(lba * (SECTOR + 96))
            f.write(frame)
        f.truncate(45000 * (SECTOR + 96))


write_chd('raw.chd', b'SLES_000.00', 'RW_RAW', raw_subchannel)
write_chd('cooked.chd', b'SLES_000.00', 'RW', cooked_subchannel)
write_chd('blank.chd', b'SLES_012.26', 'RW_RAW', None)
write_mds('sub', b'SLES_000.00', raw_subchannel)
write_mds('blank', b'SLES_012.26', None)

put('expect.txt', ('%d %d %d\n' % (DATA, PREGAP, AUDIO)).encode() + cnf + b'\n')
put('exe.bin', exe)
