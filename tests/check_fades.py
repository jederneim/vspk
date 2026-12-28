#!/usr/bin/env python3
# SPDX-License-Identifier: BSL-1.0
"""Checks that a recorded steady sound whose level is changed has no click in it.

  check_fades.py FILE.wav CHANGES [--from SECONDS]

FILE is 32-bit float, as `vspk run --record` writes it. The sound must be made of sines, so that it bends
only slowly: a jump, a gap or a repeated frame shows up as a second difference far above that of the sound
itself. The level must have changed CHANGES times, or there was nothing to check.
"""

import argparse
import array
import math
import struct
import sys

LIMIT = 4  # times the largest second difference of the undisturbed sound


def read(path):
    with open(path, "rb") as file:
        data = file.read()
    at, rate, channels = 12, 0, 0
    while at + 8 <= len(data):
        name, size = struct.unpack_from("<4sI", data, at)
        if name == b"fmt ":
            _, channels, rate = struct.unpack_from("<HHI", data, at + 8)
        if name == b"data":
            samples = array.array("f")
            body = data[at + 8:at + 8 + size]
            samples.frombytes(body[:len(body) // 4 * 4])
            return rate, [samples[c::channels] for c in range(channels)]
        at += 8 + size + size % 2
    raise ValueError("no data")


def judge(rate, samples, changes):
    """Returns the number of level changes, and the worst second difference relative to the sound's."""
    block = rate // 10
    bends, levels = [], []
    for begin in range(1, len(samples) - block, block):
        part = samples[begin - 1:begin + block + 1]
        bends.append(max(abs(part[i - 1] - 2 * part[i] + part[i + 1]) for i in range(1, len(part) - 1)))
        levels.append(math.sqrt(sum(v * v for v in part) / len(part)))
    loudest = max(levels, default=0)
    if loudest == 0:
        return 0, math.inf
    # Blocks without a change in or next to them.
    calm = [i for i in range(1, len(levels) - 1)
            if max(abs(levels[i] - levels[k]) for k in (i - 1, i + 1)) < 0.05 * loudest]
    # At the full level.
    usual = sorted(bends[i] for i in calm if levels[i] > 0.9 * loudest)
    if not usual:
        return 0, math.inf
    steady = [levels[i] for i in calm]
    found = sum(1 for a, b in zip(steady, steady[1:]) if abs(a - b) > 0.1 * loudest)
    return found, max(bends) / usual[len(usual) // 2]


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("file")
    parser.add_argument("changes", type=int)
    parser.add_argument("--from", type=float, default=0, dest="start")
    options = parser.parse_args()
    rate, channels = read(options.file)
    good = True
    for number, samples in enumerate(channels):
        found, worst = judge(rate, samples[int(options.start * rate):], options.changes)
        print(f"channel {number + 1}: {found} changes, the sharpest bend is {worst:.2f} times the sound's")
        good = good and found == options.changes and worst <= LIMIT
    return 0 if good else 1


if __name__ == "__main__":
    sys.exit(main())
