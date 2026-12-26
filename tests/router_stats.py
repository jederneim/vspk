#!/usr/bin/env python3
# SPDX-License-Identifier: BSL-1.0
"""Judges the statistics that `vspk run --stats` writes (docs/SPEC.md 7, docs/TESTING.md 5).

    router_stats.py FILE starts COUNT [--wander N]  that many sounds started on target
    router_stats.py FILE latency SECONDS            the last sound: every one-second mean is within
                                                    1 ms of the target, over at least SECONDS
    router_stats.py FILE count EVENT                print how many such events there are
    router_stats.py FILE counters                   print the counters at the end

A start is on target if its first one-second mean is within 2 frames. The time stamps of some
outputs wander by more than that (F-73). With --wander, each start may be off by N frames, and their
mean by N / 4.

Prints what it found and exits 1 if that is not good enough. Needs only the standard library.
"""
import argparse
import json
import sys

FRAME_COUNTERS = ("late", "lost", "missed", "skipped")
MAX_START_ERROR = 2  # frames
MAX_ERROR = 0.001  # seconds


def read(path):
    with open(path, encoding="utf-8") as file:
        return [json.loads(line) for line in file if line.endswith("\n")]


def sounds(records):
    """Returns for every sound its start event and the status records that measured its latency."""
    found = []
    for record in records:
        if record["event"] == "start":
            found.append((record, []))
        elif record["event"] == "status" and found and record["latency"] is not None and \
                record["start"] == found[-1][0]["start"]:
            found[-1][1].append(record)
    return found


def counters(record):
    return " ".join("%s=%d" % (name, record[name]) for name in FRAME_COUNTERS + ("restarts",))


def judge_starts(records, wanted, wander):
    all_sounds = sounds(records)
    limit = wander or MAX_START_ERROR
    failed = 0
    errors, spares = [], []
    for start, measured in all_sounds:
        spares.append(start["spare"])
        if not measured:
            print("a sound at %.1f s has no latency" % start["time"])
            failed = 1
            continue
        errors.append(measured[0]["latency"] - measured[0]["target"])
        if abs(errors[-1]) > limit:
            print("a sound at %.1f s: %+.2f frames off" % (start["time"], errors[-1]))
            failed = 1
    last = records[-1]
    for name in FRAME_COUNTERS:
        if last[name]:
            print("%s frames: %d" % (name, last[name]))
            failed = 1
    if last["restarts"]:
        print("output restarts: %d" % last["restarts"])
        failed = 1
    if len(all_sounds) != wanted:
        print("%d sounds, not %d" % (len(all_sounds), wanted))
        failed = 1
    if errors:
        mean = sum(errors) / len(errors)
        failed = failed or abs(mean) > max(limit / 4, MAX_START_ERROR)
        print("%d starts, target %d: %+.2f to %+.2f frames off, mean %+.2f; spare %d to %d frames: "
              "%s" % (len(errors), last["target"], min(errors), max(errors), mean, min(spares),
                      max(spares), " ".join(map(str, spares))))
    return failed


def judge_latency(records, seconds):
    all_sounds = sounds(records)
    if not all_sounds:
        print("no sound")
        return 1
    measured = all_sounds[-1][1]
    if not measured:
        print("no latency")
        return 1
    errors = [m["latency"] - m["target"] for m in measured]
    rate = measured[0]["rate"]
    span = measured[-1]["time"] - measured[0]["time"]
    worst = max(errors, key=abs)
    mean = sum(errors) / len(errors)
    offsets = [m["offset_ppm"] for m in measured]
    corrections = [m["correction_ppm"] for m in measured]
    print("%.0f s, target %d frames at %d Hz: %+.1f to %+.1f frames off (%+.2f ms at worst), mean "
          "%+.1f; output %+.1f to %+.1f ppm, correction %+.1f to %+.1f ppm; %s" % (
              span, measured[0]["target"], rate, min(errors), max(errors), worst / rate * 1000,
              mean, min(offsets), max(offsets), min(corrections), max(corrections),
              counters(measured[-1])))
    return int(abs(worst) / rate > MAX_ERROR or span < seconds)


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("file")
    parser.add_argument("what", choices=["starts", "latency", "count", "counters"])
    parser.add_argument("value", nargs="?")
    parser.add_argument("--wander", type=float, default=0)
    options = parser.parse_args()
    records = read(options.file)
    if not records:
        print("no statistics")
        return 1
    if options.what == "starts":
        return judge_starts(records, int(options.value), options.wander)
    if options.what == "latency":
        return judge_latency(records, float(options.value))
    if options.what == "count":
        print(sum(r["event"] == options.value for r in records))
    else:
        print(counters(records[-1]))
    return 0


if __name__ == "__main__":
    sys.exit(main())
