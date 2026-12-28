#!/usr/bin/env python3
# SPDX-License-Identifier: BSL-1.0
"""Judges the statistics that `vspk run --stats` writes (docs/SPEC.md 7, docs/TESTING.md 5).

    router_stats.py FILE starts COUNT [--wander N]  that many sounds started on target
    router_stats.py FILE latency SECONDS            the last sound: every one-second mean is within
                                                    1 ms of the target, over at least SECONDS
    router_stats.py FILE cut-off COUNT [--complete] [--wander N]
                                                    that many sounds started with the right latency;
                                                    print how much of their beginning was skipped.
                                                    With --complete that must be nothing
    router_stats.py FILE endurance SECONDS [--witness FILE --live STATS]
                                                    the last sound: as "latency", and since the first
                                                    record no frame was late, lost, missed or skipped
                                                    and no output restarted. Prints the least margin
    router_stats.py FILE summary                    print states, events, callbacks and counters
    router_stats.py FILE count EVENT                print how many such events there are
    router_stats.py FILE counters                   print the counters at the end

While the router runs; N is the number of lines the file had before the event:

    router_stats.py FILE recovered N --since T [--reason TEXT] [--playing] [--limit S]
                                                    wait until the output has been built anew and
                                                    plays, with a sound if --playing; T is when the
                                                    cause ended, in seconds since 1970
    router_stats.py FILE steady SECONDS             wait up to SECONDS until callbacks come at the
                                                    usual rate for 2 s (F-43)
    router_stats.py FILE spare N                    the first sound after each change of the output
    router_stats.py FILE quiet N SECONDS            the status has come every second for that long

A start is on target if its first one-second mean is within 2 frames. The time stamps of some
outputs wander by more than that (F-73). With --wander, each start may be off by N frames, and their
mean by N / 4 for 20 starts or more, for fewer by as much more as chance makes it vary: with 6, 1 of 20
means exceeded N / 4, though the 120 starts together were 0.6 frames off.

With --witness FILE --live STATS, "endurance" looks at what tests/witness.c wrote meanwhile; STATS is the file the
router still writes. If frames were missed, or were late or lost, only in seconds in which the witness, which has nothing
to do with the router, was stopped too, and for long enough, the machine had paused: exits 3 instead of 1. The latency has
to be right all the same.

Prints what it found and exits 1 if that is not good enough. Needs only the standard library.
"""
import argparse
import json
import math
import os
import sys
import time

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
    before, last = records[0], records[-1]
    for name in FRAME_COUNTERS + ("restarts",):
        if last[name] != before[name]:
            print("%s: %d" % (name, last[name] - before[name]))
            failed = 1
    if len(all_sounds) != wanted:
        print("%d sounds, not %d" % (len(all_sounds), wanted))
        failed = 1
    if errors:
        mean = sum(errors) / len(errors)
        chance = math.sqrt(max(1, 20 / len(errors)))
        failed = failed or abs(mean) > max(limit / 4 * chance, MAX_START_ERROR)
        print("%d starts, target %d: %+.2f to %+.2f frames off, mean %+.2f; spare %d to %d frames: "
              "%s" % (len(errors), last["target"], min(errors), max(errors), mean, min(spares),
                      max(spares), " ".join(map(str, spares))))
    return failed


def judge_cut_off(records, wanted, complete, wander):
    limit = wander or MAX_START_ERROR
    failed = 0
    all_sounds = sounds(records)
    before = records[0]
    skipped = before["skipped"]
    texts, cuts = [], []
    for start, measured in all_sounds:
        cut = start["skipped"] - skipped
        skipped = start["skipped"]
        cuts.append(1000 * cut / start["rate"])
        error = measured[0]["latency"] - measured[0]["target"] if measured else None
        texts.append("%d frames (spare %d, %s off)" % (
            cut, start["spare"], "?" if error is None else "%+.1f" % error))
        failed = failed or error is None or abs(error) > limit or (complete and cut != 0)
    last = records[-1]
    for name in ("late", "lost", "missed", "restarts"):
        if last[name] != before[name]:
            print("%s: %d" % (name, last[name] - before[name]))
            failed = 1
    if len(all_sounds) != wanted:
        print("%d sounds, not %d" % (len(all_sounds), wanted))
        failed = 1
    if cuts:
        print("target %d, reported %d; skipped %.1f to %.1f ms, mean %.1f: %s" % (
            last["target"], last["reported"], min(cuts), max(cuts), sum(cuts) / len(cuts),
            ", ".join(texts)))
    return int(failed)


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


def least_ahead(records):
    """The least number of frames that were written beyond what a callback read, in the last sound.

    Without the last status, because the driver writes nothing more when a sound ends."""
    values = [m["ahead"] for m in sounds(records)[-1][1][:-1] if m["ahead"] is not None]
    return min(values) if values else None


def troubles(witness):
    """What the witness saw: the time in seconds since 1970, and what."""
    found = []
    with open(witness, encoding="utf-8") as file:
        for line in file:
            parts = line.split()
            if len(parts) == 3 and parts[1] != "end" and line.endswith("\n"):
                found.append((float(parts[0]), parts[1], float(parts[2])))
    return found


def stopped(beside, rate):
    """For how many seconds the witness was stopped, whichever part of it."""
    spans = sorted((at - (value / rate if what == "cycle" else value / 1000), at) for at, what, value in beside)
    total, end = 0, 0
    for start, stop in spans:
        total += max(0, stop - max(start, end))
        end = max(end, stop)
    return total


def explain(records, witness, live):
    """Prints when frames went wrong and what the witness saw then. True if it saw enough each time."""
    last = read(live)[-1]
    zero = os.stat(live).st_mtime - last["time"]
    seen = troubles(witness)
    explained = True
    for before, after in zip(records, records[1:]):
        wrong = ["%s %d" % (name, after[name] - before[name]) for name in FRAME_COUNTERS
                 if after[name] != before[name]]
        if not wrong:
            continue
        beside = [t for t in seen
                  if zero + before["time"] - 0.3 <= t[0] <= zero + after["time"] + 0.1]
        frames = sum(max(0, after[name] - before[name]) for name in FRAME_COUNTERS)
        # A short stop can cost a whole buffer, and a long one more than its own time.
        enough = beside and frames <= 2 * stopped(beside, after["rate"]) * after["rate"] + after["buffer"]
        explained = explained and bool(enough)
        print("%s: %s; the witness: %s" % (
            time.strftime("%H:%M:%S", time.localtime(zero + after["time"])), ", ".join(wrong),
            ", ".join("%s %s.%03d %g" % (what, time.strftime("%H:%M:%S", time.localtime(at)),
                                         at % 1 * 1000, value) for at, what, value in beside) or
            "nothing"))
    return explained


def judge_endurance(records, seconds, witness=None, live=None):
    failed = judge_latency(records, seconds)
    if not sounds(records):
        return 1
    before, last = records[0], records[-1]
    wrong = False
    for name in FRAME_COUNTERS + ("restarts",):
        if last[name] != before[name]:
            print("%s: %d" % (name, last[name] - before[name]))
            wrong = True
            failed = failed or name == "restarts"
    if wrong and not (witness and explain(records, witness, live)):
        failed = 1
    ahead = least_ahead(records)
    print("spare %d at the start; at the least %s frames ahead, buffer %d" % (
        sounds(records)[-1][0]["spare"], ahead, last["buffer"]))
    return failed or (3 if wrong else 0)


def show_summary(records):
    statuses = [r for r in records if r["event"] == "status"]
    if statuses:
        first, last = statuses[0], statuses[-1]
        span = last["time"] - first["time"]
        print("%.0f s: states %s, %.0f callbacks/s; late %d, lost %d, missed %d, skipped %d, "
              "restarts %d" % ((span, "/".join(sorted({r["state"] for r in statuses})),
                                (last["callbacks"] - first["callbacks"]) / span if span else 0) +
                               tuple(last[n] - first[n] for n in FRAME_COUNTERS + ("restarts",))))
    for record in records:
        if record["event"] not in ("status", "start"):
            print("%.1f s: %s" % (record["time"], record["message"]))
    return 0


def follow(path, after, seconds):
    """Yields the records after that many lines as they come, for that long, then None."""
    end = time.time() + seconds
    with open(path, encoding="utf-8") as file:
        for _ in range(after):
            file.readline()
        part = ""
        while True:
            part += file.readline()
            if part.endswith("\n"):
                yield json.loads(part)
                part = ""
            elif time.time() > end:
                yield None
                return
            else:
                time.sleep(0.01)


def wait_recovered(path, after, since, reason, playing, limit):
    # What counts is when something happened, not when it is read here, which may be seconds later. A
    # record cannot be read before it is written, so the smallest difference is the closest to the
    # truth; the records that come live, once a second, make it exact.
    offset = math.inf
    built = done = None
    for record in follow(path, after, max(since + limit - time.time(), 0) + 5):
        if record is None:
            break
        now = time.time()
        offset = min(offset, now - record["time"])
        if not done:
            if record["event"] == "restart" and reason in record["message"]:
                built = record
            if built and record["state"] == "running" and (record["playing"] or not playing):
                # Without a sound the event itself says that the output plays.
                done = record if playing else built
                read_at = now
        elif now - read_at > 0.1:  # this one came live
            break
    if not done:
        print("not recovered: " + ("no sound" if built else "no restart of the output"))
        return 1
    built_after = built["time"] + offset - since
    took = done["time"] + offset - since
    print("%s: %.2f s, output %d Hz, target %d%s" % (
        built["message"], built_after, done["rate"], done["target"],
        ", sound seen %.2f s" % took if playing else ""))
    return int(built_after > limit or took > limit + 1)  # the status comes once a second


def wait_steady(path, seconds):
    last, good, begun = None, 0, time.time()
    for record in follow(path, len(read(path)), seconds):
        if record is None:
            break
        if record["event"] != "status":
            continue
        if last and record["rate"] and record["rate"] == last["rate"]:
            wanted = record["rate"] / record["buffer"] * (record["time"] - last["time"])
            normal = abs(record["callbacks"] - last["callbacks"] - wanted) <= max(3, wanted * 0.05)
            good = good + 1 if normal else 0
            if good == 2:
                print("steady after %.1f s" % (time.time() - begun))
                return 0
        last = record
    print("the output does not call back at its usual rate")
    return 1


def show_spare(records, after):
    found = {}
    wait = False
    for record in records[after:]:
        if record["event"] == "restart":
            wait = True
        elif record["event"] == "start" and wait:
            found.setdefault(record["rate"], []).append(record["spare"])
            wait = False
    for rate, spares in sorted(found.items()):
        print("%d Hz: %d first sounds after a change, spare %d to %d frames: %s" % (
            rate, len(spares), min(spares), max(spares), " ".join(map(str, spares))))
    return int(not found or min(min(s) for s in found.values()) < 0)


def judge_quiet(records, after, seconds):
    times = [r["time"] for r in records[after:] if r["event"] == "status"]
    if len(times) < 2 or times[-1] - times[0] < seconds - 2:
        print("%d status records" % len(times))
        return 1
    longest = max(b - a for a, b in zip(times, times[1:]))
    print("status every second for %.0f s, the longest pause %.2f s" % (times[-1] - times[0],
                                                                        longest))
    return int(longest > 1.5)


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("file")
    parser.add_argument("what", choices=["starts", "cut-off", "latency", "endurance", "summary", "count",
                                         "counters", "recovered", "steady", "spare", "quiet"])
    parser.add_argument("value", nargs="?")
    parser.add_argument("seconds", nargs="?", type=float)
    parser.add_argument("--since", type=float)
    parser.add_argument("--reason", default="")
    parser.add_argument("--playing", action="store_true")
    parser.add_argument("--complete", action="store_true")
    parser.add_argument("--limit", type=float, default=5)
    parser.add_argument("--wander", type=float, default=0)
    parser.add_argument("--witness")
    parser.add_argument("--live")
    options = parser.parse_args()
    if options.what == "recovered":
        return wait_recovered(options.file, int(options.value), options.since, options.reason,
                              options.playing, options.limit)
    if options.what == "steady":
        return wait_steady(options.file, float(options.value))
    records = read(options.file)
    if not records:
        print("no statistics")
        return 1
    if options.what == "starts":
        return judge_starts(records, int(options.value), options.wander)
    if options.what == "cut-off":
        return judge_cut_off(records, int(options.value), options.complete, options.wander)
    if options.what == "latency":
        return judge_latency(records, float(options.value))
    if options.what == "endurance":
        return judge_endurance(records, float(options.value), options.witness, options.live)
    if options.what == "summary":
        return show_summary(records)
    if options.what == "spare":
        return show_spare(records, int(options.value))
    if options.what == "quiet":
        return judge_quiet(records, int(options.value), options.seconds)
    if options.what == "count":
        print(sum(r["event"] == options.value for r in records))
    else:
        print(counters(records[-1]))
    return 0


if __name__ == "__main__":
    sys.exit(main())
