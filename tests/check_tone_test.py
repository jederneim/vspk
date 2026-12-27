#!/usr/bin/env python3
# SPDX-License-Identifier: BSL-1.0
"""Tests check_tone.py."""
import array
import math
import unittest

import check_tone

RATE = 48000


def tone(frames, gain=0.0025):
    return array.array("f", [gain * math.sin(2 * math.pi * 220 * n / RATE) for n in range(frames)])


def places(samples):
    return check_tone.breaks(samples, RATE, 220)[3]


class Breaks(unittest.TestCase):
    def test_whole_tone_between_silence(self):
        silence = array.array("f", [0.0] * 1000)
        first, last, amplitude, found = check_tone.breaks(silence + tone(48000) + silence, RATE, 220)
        self.assertEqual(found, [])
        self.assertLess(abs(first - 1000), 3)
        self.assertLess(abs(last - 48999), 3)
        self.assertAlmostEqual(amplitude, 0.0025, 5)

    def test_one_missing_frame_anywhere_in_the_wave(self):
        whole = tone(2000)
        for at in range(1000, 1220):
            self.assertTrue(places(whole[:at] + whole[at + 1:]), at)

    def test_repeated_and_silent_frames(self):
        whole = tone(2000)
        self.assertTrue(places(whole[:1000] + whole[999:]))
        self.assertTrue(places(whole[:1000] + array.array("f", [0.0] * 16) + whole[1016:]))

    def test_nothing_played(self):
        self.assertEqual(check_tone.breaks(array.array("f", [0.0] * 100), RATE, 220)[2], 0)


if __name__ == "__main__":
    unittest.main()
