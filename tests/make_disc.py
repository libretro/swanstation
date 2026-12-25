#!/usr/bin/env python3
"""make_disc.py dir [name [xa]]: writes dir/name.cue and dir/name.bin (name
defaults to disc), a small Mode 2 data track plus an audio track, so CD-ROM
commands have something to read. With xa the tracks are longer, the data one
has sectors of compressed audio from sector 300 on, three channels of file 1
in different formats between data sectors, and the audio one is a sweep."""
import os
import random
import sys

work = sys.argv[1]
name = sys.argv[2] if len(sys.argv) > 2 else 'disc'
xa = len(sys.argv) > 3 and sys.argv[3] == 'xa'
rng = random.Random(1)
data_sectors = 600 if xa else 300


def bcd(v):
    return ((v // 10) << 4) | (v % 10)


def xa_channel(lba):
    """The channel of sector lba, 0 to 2, or None for a data sector."""
    return (lba % 8) // 2 if xa and lba >= 300 and lba % 2 and lba % 8 != 7 else None


def xa_sector(lba, channel):
    # stereo 37.8 kHz 4-bit, mono 18.9 kHz 4-bit, stereo 18.9 kHz 8-bit
    coding = (0x01, 0x04, 0x15)[channel]
    submode = 0x64 | (0x80 if lba >= 500 and lba % 64 < 8 else 0)
    out = bytes([1, channel, submode, coding]) * 2
    for _ in range(18):
        head = [((rng.randrange(4) << 4) | rng.randrange(4, 9)) for _ in range(8)]
        out += bytes(head[:4] + head[:4] + head[4:] + head[4:])
        out += bytes(rng.getrandbits(8) for _ in range(112))
    return out + bytes(2352 - 16 - len(out))


data = bytearray()
for lba in range(data_sectors):
    pos = lba + 150
    data += b'\x00' + b'\xff' * 10 + b'\x00' + bytes([bcd(pos // 4500), bcd((pos // 75) % 60), bcd(pos % 75), 2])
    if xa_channel(lba) is not None:
        data += xa_sector(lba, xa_channel(lba))
    else:
        data += (bytes([0, 0, 8, 0]) * 2 if xa else bytes(8)) + bytes(rng.getrandbits(8) for _ in range(2352 - 24))
if xa:
    audio = b''.join(((i * i // 64) % 40000 - 20000).to_bytes(2, 'little', signed=True) for i in range(1176 * 300))
else:
    audio = bytes(rng.getrandbits(8) for _ in range(2352 * 150))

with open(os.path.join(work, name + '.bin'), 'wb') as f:
    f.write(data + audio)
with open(os.path.join(work, name + '.cue'), 'w') as f:
    f.write('FILE "' + name + '.bin" BINARY\n'
            '  TRACK 01 MODE2/2352\n'
            '    INDEX 01 00:00:00\n'
            '  TRACK 02 AUDIO\n'
            '    INDEX 01 00:%02d:00\n' % (data_sectors // 75))
