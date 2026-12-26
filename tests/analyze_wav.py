#!/usr/bin/env python3
# SPDX-License-Identifier: BSL-1.0
"""Checks which test tones (tests/tone.c) are in which channel of a WAV file, and how loud.

    analyze_wav.py FILE                      print a table of levels in dBFS
    analyze_wav.py FILE --expect 1,2,-,3 [--gain 0.1] [--tolerance 0.1] [--floor -80]
    analyze_wav.py FILE --expect 1*0.5+3*0.35,2*0.5+3*0.35 --from 1.5

--expect names, for each channel of the file in order, the client channels whose tones must be there
("-" = silence), each with a factor for the gain if it is not 1. Exits 1 unless every tone is only
in its channels, within the tolerance (dB) of its level, and everything else, including the noise
between the tones, is below the floor (dBFS). Looks at half a second, from the time --from on.
Takes 16-bit and 32-bit float files. Needs only the standard library.
"""
import argparse
import array
import math
import struct
import sys

TONES = [220 + 110 * k for k in range(8)]


def read_wav(path):
    """Returns the rate and one list of samples (full scale = 1) for each channel."""
    with open(path, "rb") as file:
        data = file.read()
    if data[:4] != b"RIFF" or data[8:12] != b"WAVE":
        raise ValueError("not a WAV file")
    at, form = 12, None
    while at + 8 <= len(data):
        name, size = data[at:at + 4], struct.unpack("<I", data[at + 4:at + 8])[0]
        body = data[at + 8:at + 8 + size]
        if name == b"fmt ":
            form = struct.unpack("<HHIIHH", body[:16])
            if form[0] == 0xFFFE:  # extensible: the real format follows
                form = (struct.unpack("<H", body[24:26])[0],) + form[1:]
        elif name == b"data":
            if form is None:
                break
            kind, channels, rate, _, _, bits = form
            if (kind, bits) == (3, 32):
                samples, scale = array.array("f"), 1.0
            elif (kind, bits) == (1, 16):
                samples, scale = array.array("h"), 1 / 32768
            else:
                raise ValueError("format %d with %d bits" % (kind, bits))
            frame = channels * bits // 8
            samples.frombytes(body[:len(body) // frame * frame])
            if sys.byteorder == "big":
                samples.byteswap()
            return rate, [[v * scale for v in samples[c::channels]] for c in range(channels)]
        at += 8 + size + size % 2
    raise ValueError("no samples")


def decibels(amplitude):
    return 20 * math.log10(amplitude) if amplitude > 1e-9 else -180.0


def analyze(samples, rate):
    """Returns the level of each test tone and of the rest, in dBFS (peak of a sine)."""
    # All tones have whole cycles in 0.1 s, so they do not leak into each other.
    count = len(samples) // (rate // 10) * (rate // 10)
    count = min(count, rate // 2)
    if count == 0:
        raise ValueError("too short")
    samples = samples[:count]
    power = sum(v * v for v in samples) / count
    levels = []
    for tone in TONES:
        step = 2 * math.pi * tone / rate
        re = sum(v * math.cos(step * i) for i, v in enumerate(samples)) * 2 / count
        im = sum(v * math.sin(step * i) for i, v in enumerate(samples)) * 2 / count
        levels.append(math.hypot(re, im))
        power -= levels[-1] ** 2 / 2
    return [decibels(level) for level in levels], decibels(math.sqrt(max(power, 0) * 2))


def parse_expected(text):
    """Returns a dictionary from tone (from 1) to factor for each channel."""
    channels = []
    for channel in text.split(","):
        tones = {}
        for part in channel.split("+") if channel != "-" else []:
            tone, _, factor = part.partition("*")
            tones[int(tone)] = float(factor or 1)
        channels.append(tones)
    return channels


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("file")
    parser.add_argument("--expect")
    parser.add_argument("--gain", type=float, default=0.1)
    parser.add_argument("--tolerance", type=float, default=0.1)
    parser.add_argument("--floor", type=float, default=-80)
    parser.add_argument("--from", type=float, default=0, dest="start")
    options = parser.parse_args()
    rate, channels = read_wav(options.file)

    print("channel " + "".join("%8d" % (k + 1) for k in range(len(TONES))) + "    rest")
    table = [analyze(samples[int(options.start * rate):], rate) for samples in channels]
    for c, (levels, rest) in enumerate(table):
        print("%7d " % (c + 1) + "".join("%8.2f" % v for v in levels) + "%8.2f" % rest)
    if options.expect is None:
        return 0

    expected = parse_expected(options.expect)
    if len(expected) != len(channels):
        parser.error("%d channels expected, %d found" % (len(expected), len(channels)))
    failed = 0
    for c, (levels, rest) in enumerate(table):
        for k, level in enumerate(levels):
            if k + 1 in expected[c]:
                wanted = decibels(options.gain * expected[c][k + 1])
                good = abs(level - wanted) <= options.tolerance
            else:
                good = level < options.floor
            if not good:
                print("channel %d: tone %d at %.2f dBFS" % (c + 1, k + 1, level))
                failed = 1
        if rest >= options.floor:
            print("channel %d: something else at %.2f dBFS" % (c + 1, rest))
            failed = 1
    return failed


if __name__ == "__main__":
    sys.exit(main())
