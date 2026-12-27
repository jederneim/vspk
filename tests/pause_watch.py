#!/usr/bin/env python3
# SPDX-License-Identifier: BSL-1.0
"""Prints when this process did not run for 50 ms or more, until it is ended.

It does nothing but sleep, so on a machine that is not loaded this means that the whole machine has
stood still, as a virtual one does now and then (docs/FINDINGS.md F-86).
"""
import datetime
import time

STEP = 0.005
LIMIT = 0.05


def main():
    last = time.monotonic()
    while True:
        time.sleep(STEP)
        now = time.monotonic()
        if now - last > LIMIT:
            print("%s stood still for %.0f ms" % (
                datetime.datetime.now().strftime("%Y-%m-%d %H:%M:%S.%f")[:-3], (now - last) * 1000),
                  flush=True)
        last = now


if __name__ == "__main__":
    main()
