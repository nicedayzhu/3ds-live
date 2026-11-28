"""Summarize a capture30 report written by the Old 3DS module."""
import argparse
import csv
import math
from collections import Counter
from pathlib import Path


def summarize(path):
    with path.open(encoding="ascii", newline="") as stream:
        header = stream.readline()
        if not header.startswith("# build="):
            raise ValueError("missing capture30 header")
        meta = dict(field.split("=", 1) for field in header[2:].split())
        rows = list(csv.DictReader(stream))
    hz, slots = int(meta["hz"]), int(meta["slots"])
    if (hz != 30 or not 0 <= slots <= 900 or len(rows) != slots
            or meta["result"] not in {"cancelled", "complete"}
            or (meta["result"] == "complete" and slots != 900)):
        raise ValueError("invalid or incomplete capture30 report")
    success = {"first", "same", "changed"}
    outcomes = Counter()
    durations = []
    locations = Counter()
    on_time = changed_on_time = 0
    for i, row in enumerate(rows):
        state = row["outcome"]
        if int(row["slot"]) != i or state not in success | {"missed", "failed", "interrupted"}:
            raise ValueError(f"invalid slot {i}")
        outcomes[state] += 1
        if state in success:
            durations.append(int(row["capture_us"]))
            locations[row["source"]] += 1
            on_time += int(row["on_time"])
            changed_on_time += int(row["on_time"]) * (state == "changed")
    elapsed = int(meta["elapsed_us"]) / 1e6
    seconds = max(elapsed, slots / hz) if meta["result"] == "complete" else elapsed
    print(f'{meta["result"]}  build {meta["build"]}  {slots} slots  {seconds:.3f} s')
    print(f'success {len(durations)}, on time {on_time}, changed on time {changed_on_time}, '
          f'same {outcomes["same"]}, failed {outcomes["failed"]}, missed {outcomes["missed"]}, '
          f'interrupted {outcomes["interrupted"]}')
    if seconds:
        print(f'capture {len(durations)/seconds:.2f} FPS, on time {on_time/seconds:.2f} FPS, '
              f'changed {outcomes["changed"]/seconds:.2f} FPS (first sample excluded)')
    if durations:
        durations.sort()
        print("read + sample (ms):", ", ".join(
            f"p{q} {durations[math.ceil(len(durations)*q/100)-1]/1000:.2f}"
            for q in (50, 95, 99, 100)))
        print("successful reads by source:", dict(locations))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("report", type=Path)
    args = parser.parse_args()
    try:
        summarize(args.report)
    except (OSError, KeyError, TypeError, ValueError) as error:
        parser.exit(1, f"{args.report}: {error}\n")
