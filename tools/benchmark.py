#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Compare process CPU time from reset over an equal number of emulated frames."""
import argparse
import resource
import statistics
import subprocess
from pathlib import Path


def cpu_seconds(command):
    before = resource.getrusage(resource.RUSAGE_CHILDREN)
    subprocess.run(command, check=True, stdout=subprocess.DEVNULL)
    after = resource.getrusage(resource.RUSAGE_CHILDREN)
    return after.ru_utime - before.ru_utime + after.ru_stime - before.ru_stime


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("rom", type=Path)
    parser.add_argument("--region", choices=["E", "U", "J"], required=True)
    parser.add_argument("--mkit", default="build/mkit-run")
    parser.add_argument("--blastem", default="blastem")
    parser.add_argument("--frames", type=int, default=3600)
    parser.add_argument("--repeats", type=int, default=5)
    args = parser.parse_args()
    if args.frames < 1 or args.repeats < 1:
        parser.error("frames and repeats must be positive")
    commands = [
        [args.mkit, args.rom, "--region", args.region, "--frames", str(args.frames)],
        [args.blastem, "-r", args.region, "-b", str(args.frames), args.rom],
    ]
    times = [[], []]
    for command in commands:
        cpu_seconds(command)
    for n in range(args.repeats):
        for index in (n % 2, 1 - n % 2):
            times[index].append(cpu_seconds(commands[index]))
    mkit, blastem = map(statistics.median, times)
    print(f"{args.rom.name}, {args.region}, {args.frames} frames, {args.repeats} measured runs")
    for name, runs in zip(("MKit", "BlastEm"), times):
        print(f"{name:7} " + " ".join(f"{value:.4f}" for value in runs) + " CPU seconds")
    print(f"Median MKit {mkit:.4f}s, BlastEm {blastem:.4f}s, MKit/BlastEm {mkit / blastem:.3f}")
    return int(mkit >= blastem)


if __name__ == "__main__":
    raise SystemExit(main())
