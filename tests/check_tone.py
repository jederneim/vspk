#!/usr/bin/env python3
# SPDX-License-Identifier: BSL-1.0
"""Searches a recording for breaks in a tone (docs/TESTING.md 3).

    check_tone.py FILE.wav [--hz F] [--channel N] [--seconds S]

FILE.wav is one that `vspk run --record` has written while vspk-tone played a single sound: 32-bit
float. A sine follows from its last two samples: x[n+1] = 2 cos(w) x[n] - x[n-1]. A frame that is
missing, repeated or silent breaks this, wherever in the wave it is. The tone must last for S seconds.
Exits 1 if there is a break. Needs only the standard library.
"""
import argparse
import array
import math
import struct
import sys

LIMIT = 1e-4  # of the amplitude; one missing frame gives (2 pi F / rate)^2 or more


def read(path):
    """Returns the rate, the number of channels and the samples."""
    with open(path, "rb") as file:
        data = file.read()
    if data[:4] != b"RIFF" or data[8:12] != b"WAVE":
        raise ValueError("not a WAV file")
    at, rate, channels = 12, 0, 0
    while at + 8 <= len(data):
        name, size = data[at:at + 4], struct.unpack_from("<I", data, at + 4)[0]
        at += 8
        if name == b"fmt ":
            channels, rate = struct.unpack_from("<HI", data, at + 2)
            if struct.unpack_from("<H", data, at + 14)[0] != 32:
                raise ValueError("not 32 bits")
        elif name == b"data":
            samples = array.array("f")
            size = min(size, len(data) - at)
            samples.frombytes(data[at:at + size - size % 4])
            return rate, channels, samples
        at += size + size % 2
    raise ValueError("no data")


def breaks(samples, rate, hz):
    """Returns the first and last frame of the tone, its amplitude and the frames where it breaks."""
    amplitude = max(map(abs, samples), default=0)
    if amplitude == 0:
        return 0, 0, 0, []
    first = next(i for i, x in enumerate(samples) if x)
    last = next(i for i in range(len(samples) - 1, -1, -1) if samples[i])
    factor = 2 * math.cos(2 * math.pi * hz / rate)
    limit = LIMIT * amplitude
    found = []
    a, b = samples[first], samples[first + 1] if first < last else 0
    for i in range(first + 2, last + 1):
        c = samples[i]
        if abs(c - factor * b + a) > limit:
            found.append(i)
        a, b = b, c
    return first, last, amplitude, found


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("file")
    parser.add_argument("--hz", type=float, default=220)
    parser.add_argument("--channel", type=int, default=1)
    parser.add_argument("--seconds", type=float, default=0)
    options = parser.parse_args()
    rate, channels, samples = read(options.file)
    first, last, amplitude, found = breaks(samples[options.channel - 1::channels], rate, options.hz)
    seconds = (last - first) / rate
    print("%.1f s of %g Hz, amplitude %.5f, %d breaks%s" % (
        seconds, options.hz, amplitude, len(found),
        "".join(" %.3f s" % ((i - first) / rate) for i in found[:10])))
    return int(amplitude == 0 or bool(found) or seconds < options.seconds)


if __name__ == "__main__":
    sys.exit(main())
