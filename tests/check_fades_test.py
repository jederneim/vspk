# SPDX-License-Identifier: BSL-1.0
"""check_fades.py finds clicks and does not take a fade for one."""
import math

from check_fades import LIMIT, judge

RATE = 48000


def sound(gain, damage=lambda samples: samples):
    return damage([gain(n / RATE) * 0.03 * (math.sin(2 * math.pi * 220 * n / RATE) +
                                            math.sin(2 * math.pi * 330 * n / RATE + 1))
                   for n in range(3 * RATE)])


def fade(t):  # 0.5 to 0.1 at 1 s and back at 2 s, within 20 ms
    if t < 1.5:
        return 0.5 - 0.4 * min(max((t - 1) / 0.02, 0), 1)
    return 0.1 + 0.4 * min(max((t - 2) / 0.02, 0), 1)


def drop(samples):
    del samples[RATE // 2 + 40:RATE // 2 + 60]
    return samples


def step(t):
    return 0.5 if t < 1 or t >= 2 else 0.1


assert judge(RATE, sound(fade), 2)[0] == 2
assert judge(RATE, sound(fade), 2)[1] <= LIMIT
assert judge(RATE, sound(step), 2)[1] > LIMIT
assert judge(RATE, sound(fade, drop), 2)[1] > LIMIT
assert judge(RATE, sound(lambda t: 0.5), 0)[0] == 0
assert judge(RATE, sound(lambda t: 0.0), 0)[1] > LIMIT
print("ok")
