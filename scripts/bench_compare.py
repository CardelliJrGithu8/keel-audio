#!/usr/bin/env python3
"""Compares two keel bench JSON files and reports regressions (docs/adr/0016).

Usage: bench_compare.py <baseline.json> <current.json> [--threshold 0.05] [--fail-on-regression]
A benchmark regresses when its median time grows by more than the threshold fraction.
"""

from __future__ import annotations

import argparse
import json
import sys
from pathlib import Path


def load(path: Path) -> dict[str, dict]:
    document = json.loads(path.read_text(encoding="utf-8"))
    if document.get("keel_bench") != 1:
        raise SystemExit(f"{path}: not a keel bench file")
    return {r["name"]: r for r in document["results"]}


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("baseline", type=Path)
    parser.add_argument("current", type=Path)
    parser.add_argument("--threshold", type=float, default=0.05)
    parser.add_argument("--fail-on-regression", action="store_true")
    args = parser.parse_args()

    baseline = load(args.baseline)
    current = load(args.current)

    print(f"{'benchmark':44} {'baseline ns':>12} {'current ns':>12} {'change':>8}  status")
    regressions = 0
    improvements = 0
    for name in sorted(current):
        now = current[name]["median_ns"]
        if name not in baseline:
            print(f"{name:44} {'-':>12} {now:12.1f} {'-':>8}  new")
            continue
        before = baseline[name]["median_ns"]
        if before <= 0.0:
            continue
        change = (now - before) / before
        if change > args.threshold:
            status = "REGRESSION"
            regressions += 1
        elif change < -args.threshold:
            status = "faster"
            improvements += 1
        else:
            status = "ok"
        print(f"{name:44} {before:12.1f} {now:12.1f} {change * 100:7.1f}%  {status}")
    for name in sorted(set(baseline) - set(current)):
        print(f"{name:44} {baseline[name]['median_ns']:12.1f} {'-':>12} {'-':>8}  missing")

    print(f"\n{regressions} regression(s), {improvements} improvement(s), threshold {args.threshold * 100:.1f}%")
    if regressions and args.fail_on_regression:
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
