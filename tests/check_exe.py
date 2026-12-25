#!/usr/bin/env python3
"""check_exe.py run.log address:number:first:count...: RAM from a dump that
starts at address 10000h has to hold count words of a program from make_exe.py,
from its word first on, at each of these addresses. Number 0 is zeros."""
import sys

words = {}
for line in open(sys.argv[1]):
    fields = line.split()
    if len(fields) == 2 and len(fields[0]) == 8:
        words[int(fields[0], 16)] = int(fields[1], 16)

for part in sys.argv[2:]:
    address, number, first, count = (int(x, 0) for x in part.split(':'))
    for i in range(count):
        want = (number << 24) | (first + i) if number else 0
        got = words.get(address + i * 4)
        if got != want:
            sys.exit('exe: %08x holds %s, expected %08x' % (address + i * 4, 'nothing' if got is None else '%08x' % got, want))
