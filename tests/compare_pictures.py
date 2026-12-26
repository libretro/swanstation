#!/usr/bin/env python3
"""compare_pictures.py a.ppm b.ppm percent: two renderers' pictures of one
thing. How they round may differ, but no more than percent in a hundred pixels
may be plainly another colour."""
import sys


def picture(name):
    with open(name, "rb") as f:
        kind, size, _, pixels = f.read().split(b"\n", 3)
    if kind != b"P6":
        sys.exit(name + ": not a picture")
    return size.decode(), pixels


(size_a, a), (size_b, b) = picture(sys.argv[1]), picture(sys.argv[2])
if size_a != size_b:
    sys.exit("%s against %s pixels" % (size_a, size_b))
if len(set(a[i:i + 3] for i in range(0, len(a), 3))) < 8:
    sys.exit("next to nothing is in the picture")
far = set(i // 3 for i, (p, q) in enumerate(zip(a, b)) if abs(p - q) > 48)
part = 300.0 * len(far) / len(a)
print("%.3f%% of the pixels plainly different" % part)
if part > float(sys.argv[3]):
    # which of them is the sharper: how much its neighbours differ, on average
    print("neighbours differ by %.3f in the first and %.3f in the second, which is %+.3f brighter" % (
        sum(abs(p - q) for p, q in zip(a, a[3:])) / len(a), sum(abs(p - q) for p, q in zip(b, b[3:])) / len(b),
        (sum(b) - sum(a)) / len(a)))
    sys.exit(1)
