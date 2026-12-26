#!/usr/bin/env python3
# SPDX-License-Identifier: BSL-1.0
"""Checks the analyzer itself, with files made here."""
import array
import math
import os
import struct
import subprocess
import sys
import tempfile

ANALYZER = os.path.join(os.path.dirname(os.path.abspath(__file__)), "analyze_wav.py")


def write(path, channels, rate, bits):
    count = len(channels[0])
    if bits == 32:
        samples = array.array("f", [ch[i] for i in range(count) for ch in channels])
    else:
        samples = array.array("h", [round(ch[i] * 32767) for i in range(count) for ch in channels])
    data = samples.tobytes()
    frame = len(channels) * bits // 8
    with open(path, "wb") as file:
        file.write(struct.pack("<4sI4s4sIHHIIHH4sI", b"RIFF", 36 + len(data), b"WAVE", b"fmt ", 16,
                               3 if bits == 32 else 1, len(channels), rate, rate * frame, frame,
                               bits, b"data", len(data)))
        file.write(data)


def tone(k, gain, rate, seconds=0.5):
    step = 2 * math.pi * (220 + 110 * (k - 1)) / rate
    return [gain * math.sin(step * i) for i in range(int(rate * seconds))]


def run(path, *arguments):
    return subprocess.run([sys.executable, ANALYZER, path, *arguments],
                          stdout=subprocess.DEVNULL, check=False).returncode


failed = 0


def check(what, got, wanted):
    global failed
    if got != wanted:
        print("FAIL %s: exit %d, not %d" % (what, got, wanted))
        failed = 1


with tempfile.TemporaryDirectory() as folder:
    path = os.path.join(folder, "test.wav")
    for rate in (44100, 48000):
        for bits in (16, 32):
            silent = [0.0] * (rate // 2)
            good = [tone(2, 0.1, rate), tone(1, 0.1, rate), silent]
            write(path, good, rate, bits)
            name = "%d Hz, %d bit: " % (rate, bits)
            check(name + "right", run(path, "--expect", "2,1,-"), 0)
            check(name + "swapped", run(path, "--expect", "1,2,-"), 1)
            check(name + "missing", run(path, "--expect", "2,1,3"), 1)
            check(name + "level", run(path, "--expect", "2,1,-", "--gain", "0.102"), 1)
    rate = 48000
    leak = [a + b for a, b in zip(tone(1, 0.1, rate), tone(5, 0.0002, rate))]
    write(path, [leak], rate, 32)
    check("a leak of -74 dBFS", run(path, "--expect", "1"), 1)
    dropout = tone(1, 0.1, rate)
    dropout[10000:10048] = [0.0] * 48
    write(path, [dropout], rate, 32)
    check("a dropout of 1 ms", run(path, "--expect", "1"), 1)
    mix = [a + b for a, b in zip(tone(1, 0.05, rate), tone(3, 0.02, rate))]
    write(path, [[0.0] * 4800 + mix, [0.0] * (len(mix) + 4800)], rate, 32)
    check("a mix", run(path, "--expect", "1*0.5+3*0.2,-", "--from", "0.1"), 0)
    check("a mix, wrong factor", run(path, "--expect", "1*0.5+3*0.3,-", "--from", "0.1"), 1)
    check("a mix, tone too many", run(path, "--expect", "1*0.5,-", "--from", "0.1"), 1)
    check("from the wrong place", run(path, "--expect", "1*0.5+3*0.2,-"), 1)
sys.exit(failed)
