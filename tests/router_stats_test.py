#!/usr/bin/env python3
# SPDX-License-Identifier: BSL-1.0
"""Tests how router_stats.py tells a machine that paused from a router that lost frames."""
import json
import os
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
ZERO = 1000000.0  # when the router started, in seconds since 1970


def records(changes, latency=1000.0):
    """30 s of status; changes: {second: {counter: frames}}"""
    counts = {"late": 0, "lost": 0, "missed": 0, "skipped": 0, "restarts": 0}
    found = []
    for second in range(31):
        for name, frames in changes.get(second, {}).items():
            counts[name] += frames
        if second == 1:
            found.append(dict(counts, event="start", time=1.0, start=1, spare=100, rate=48000))
        found.append(dict(counts, event="status", time=float(second), start=1, latency=latency,
                          target=1000, rate=48000, offset_ppm=0, correction_ppm=0, ahead=500,
                          buffer=512, state="running"))
    return found


def judge(changes, witness, **options):
    """The exit code, with those lines of the witness or none at all."""
    with tempfile.TemporaryDirectory() as directory:
        stats, seen = os.path.join(directory, "stats"), os.path.join(directory, "witness")
        lines = records(changes, **options)
        with open(stats, "w", encoding="utf-8") as file:
            file.writelines(json.dumps(line) + "\n" for line in lines)
        os.utime(stats, (ZERO + lines[-1]["time"],) * 2)
        extra = []
        if witness is not None:
            with open(seen, "w", encoding="utf-8") as file:
                file.writelines("%.3f %s %g\n" % (ZERO + at, what, value)
                                for at, what, value in witness)
            extra = ["--witness", seen, "--live", stats]
        return subprocess.run([sys.executable, os.path.join(HERE, "router_stats.py"), stats,
                               "endurance", "20"] + extra, stdout=subprocess.DEVNULL,
                              check=False).returncode


def check(name, found, wanted):
    if found != wanted:
        sys.exit("%s: exit %d, not %d" % (name, found, wanted))


MISSED = {10: {"missed": 512}}
check("nothing wrong", judge({}, []), 0)
check("nothing wrong, though the machine paused", judge({}, [(9.5, "wake", 12)]), 0)
check("missed, no witness", judge(MISSED, None), 1)
check("missed, the witness saw nothing", judge(MISSED, []), 1)
check("missed while the machine paused", judge(MISSED, [(9.5, "wake", 12)]), 3)
check("the pause was at another time", judge(MISSED, [(12.0, "wake", 12), (8.5, "cycle", 512)]), 1)
check("the pause was much shorter", judge({10: {"missed": 4096}}, [(9.5, "wake", 12), (9.501, "late", 13)]), 1)
check("several pauses", judge({10: {"missed": 2048}}, [(9.2, "wake", 12), (9.5, "wake", 9)]), 3)
check("one of two moments", judge({10: {"missed": 512}, 20: {"late": 40}}, [(9.5, "wake", 12)]), 1)
check("both moments", judge({10: {"missed": 512}, 20: {"late": 40}},
                            [(9.5, "wake", 12), (19.7, "cycle", 512)]), 3)
check("the output restarted", judge({10: {"missed": 512, "restarts": 1}}, [(9.5, "wake", 12)]), 1)
check("the latency is wrong", judge(MISSED, [(9.5, "wake", 12)], latency=1100.0), 1)
