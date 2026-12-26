#!/usr/bin/env python3
# SPDX-License-Identifier: BSL-1.0
"""Reads the files of wav_test.cpp with the reader of tests/analyze_wav.py.

    wav_test.py TESTS_DIRECTORY FILES_DIRECTORY
"""
import sys

sys.dont_write_bytecode = True
sys.path.insert(0, sys.argv[1])
import analyze_wav  # noqa: E402

for name, channels, rate in (("two.wav", 2, 48000), ("eight.wav", 8, 192000)):
    found_rate, samples = analyze_wav.read_wav("%s/%s" % (sys.argv[2], name))
    assert found_rate == rate, found_rate
    assert len(samples) == channels, len(samples)
    for c, channel in enumerate(samples):
        expected = [f % 4096 / 4096 - c / 8 for f in range(1512)]
        assert list(channel) == expected, "%s, channel %d" % (name, c)
