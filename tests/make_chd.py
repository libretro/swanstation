#!/usr/bin/env python3
"""make_chd.py dir [name]: writes dir/name.chd from the dir/name.bin that
make_disc.py made (name defaults to disc): a version 5 CHD with its hunks
stored uncompressed, a Mode 2 data track of 300 frames and an audio track of
150, each frame followed by 96 bytes of empty subchannel and the audio
samples in the big-endian order CHD keeps them in."""
import os
import struct
import sys

work = sys.argv[1]
name = sys.argv[2] if len(sys.argv) > 2 else 'disc'

SECTOR = 2352
UNIT = SECTOR + 96
HUNK = UNIT * 8
HEADER = 124
TRACKS = ((300, 'MODE2_RAW'), (150, 'AUDIO'))

with open(os.path.join(work, name + '.bin'), 'rb') as f:
    disc = f.read()

units = bytearray()
frame = 0
for frames, kind in TRACKS:
    for _ in range(frames):
        sector = bytearray(disc[frame * SECTOR:(frame + 1) * SECTOR])
        if kind == 'AUDIO':
            sector[0::2], sector[1::2] = sector[1::2], sector[0::2]
        units += sector + bytes(96)
        frame += 1
    # each track is padded to a multiple of 4 frames
    units += bytes(UNIT * (-frames % 4))
logical = len(units)
units += bytes(-len(units) % HUNK)
hunks = len(units) // HUNK

# header, then the map (one hunk-sized offset per hunk), then the hunks on a
# hunk boundary, then the metadata chain
map_offset = HEADER
data_offset = -(-(map_offset + 4 * hunks) // HUNK) * HUNK
meta_offset = data_offset + len(units)

meta = bytearray()
for i, (frames, kind) in enumerate(TRACKS):
    text = ('TRACK:%d TYPE:%s SUBTYPE:NONE FRAMES:%d PREGAP:0 PGTYPE:MODE1 PGSUB:NONE POSTGAP:0'
            % (i + 1, kind, frames)).encode() + b'\x00'
    entry_end = meta_offset + len(meta) + 16 + len(text)
    meta += struct.pack('>4sIQ', b'CHT2', (1 << 24) | len(text), entry_end if i + 1 < len(TRACKS) else 0)
    meta += text

header = struct.pack('>8sII4IQQQII', b'MComprHD', HEADER, 5, 0, 0, 0, 0, logical, map_offset, meta_offset,
                     HUNK, UNIT) + bytes(60)

with open(os.path.join(work, name + '.chd'), 'wb') as f:
    f.write(header)
    f.write(b''.join(struct.pack('>I', data_offset // HUNK + i) for i in range(hunks)))
    f.write(bytes(data_offset - HEADER - 4 * hunks))
    f.write(units)
    f.write(meta)
