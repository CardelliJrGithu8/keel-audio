#!/usr/bin/env python3
"""What the four-leg gate's logs say it cost: per leg, how long the build took and how many steps it ran, how long
the tests took, and which tests the time went to. Reads logs written by scripts/four_legs.ps1.

    python scripts/gate_times.py <log or directory> [...] [--json] [--top N]

Numbers come from the logs' own timestamps and from ctest's own per-test seconds, never from anywhere else. A leg
whose log has no TEST line (a build that failed, a run that was stopped) is counted as incomplete and left out of
the medians.
"""
import json
import os
import re
import statistics
import sys

LEG = re.compile(r"^=== (BUILD|TEST) (\S+) (\S+) (\d\d):(\d\d):(\d\d)")
END = re.compile(r"^end (\d\d):(\d\d):(\d\d)")
STEP = re.compile(r"^\[(\d+)/(\d+)\] ")
TEST = re.compile(r"Test\s+#\d+: (\S+) \.+\s*(\*\*\*\w+|Passed|\S+).*?([\d.]+) sec")
VERDICT = re.compile(r"^ALL FOUR LEGS GREEN: (True|False)(.*)")


def seconds(h, m, s):
    return int(h) * 3600 + int(m) * 60 + int(s)


def span(start, end):
    return (end - start) % 86400  # a gate may cross midnight; none lasts a day


def read(path):
    """One log -> {'legs': [...], 'verdict': ..., 'tests': {name: [seconds per leg]}}."""
    legs, tests, verdict, last_mark, current = [], {}, None, None, None
    with open(path, "r", encoding="utf-8", errors="replace") as handle:
        for raw in handle:
            line = raw.lstrip("﻿").rstrip("\r\n")
            mark = LEG.match(line)
            if mark:
                kind, tree, config, h, m, s = mark.groups()
                now = seconds(h, m, s)
                if kind == "BUILD":
                    if current is not None and current.get("test_start") is not None and current.get("test_seconds") is None:
                        current["test_seconds"] = span(current["test_start"], now)
                    current = {"tree": tree, "config": config, "build_start": now, "build_seconds": None,
                               "steps": 0, "test_start": None, "test_seconds": None, "tests_run": 0}
                    legs.append(current)
                elif current is not None:
                    current["build_seconds"] = span(current["build_start"], now)
                    current["test_start"] = now
                last_mark = now
                continue
            if current is not None:
                step = STEP.match(line)
                if step and current["test_start"] is None:
                    current["steps"] = max(current["steps"], int(step.group(2)))
                    continue
                test = TEST.search(line)
                if test and current["test_start"] is not None:
                    current["tests_run"] += 1
                    tests.setdefault(test.group(1), []).append(float(test.group(3)))
                    continue
            end = END.match(line)
            if end and current is not None and current.get("test_start") is not None and current.get("test_seconds") is None:
                current["test_seconds"] = span(current["test_start"], seconds(*end.groups()))
            found = VERDICT.match(line)
            if found:
                verdict = found.group(1) == "True"
    return {"path": path, "legs": legs, "verdict": verdict, "tests": tests}


def collect(paths):
    logs = []
    for path in paths:
        if os.path.isdir(path):
            for name in sorted(os.listdir(path)):
                if name.endswith(".log") and "legs" in name:
                    logs.append(read(os.path.join(path, name)))
        else:
            logs.append(read(path))
    return [log for log in logs if log["legs"]]


def summarise(logs, top):
    complete = [log for log in logs if len(log["legs"]) == 4 and all(leg["test_seconds"] is not None for leg in log["legs"])]
    out = {"logs": len(logs), "complete_four_leg_runs": len(complete),
           "green": sum(1 for log in complete if log["verdict"]), "per_leg": {}, "whole_gate": {}, "tests": []}
    if not complete:
        return out
    totals = []
    by_leg = {}
    for log in complete:
        total = 0
        for leg in log["legs"]:
            key = leg["tree"].replace("gate-", "") + " " + leg["config"]
            entry = by_leg.setdefault(key, {"build": [], "test": [], "steps": [], "tests_run": []})
            entry["build"].append(leg["build_seconds"])
            entry["test"].append(leg["test_seconds"])
            entry["steps"].append(leg["steps"])
            entry["tests_run"].append(leg["tests_run"])
            total += leg["build_seconds"] + leg["test_seconds"]
        totals.append(total)
    for key, entry in by_leg.items():
        out["per_leg"][key] = {
            "runs": len(entry["build"]),
            "build_seconds_median": statistics.median(entry["build"]), "build_seconds_max": max(entry["build"]),
            "build_steps_median": statistics.median(entry["steps"]), "build_steps_max": max(entry["steps"]),
            "test_seconds_median": statistics.median(entry["test"]), "test_seconds_max": max(entry["test"]),
            "tests_run_median": statistics.median(entry["tests_run"]),
        }
    out["whole_gate"] = {"seconds_median": statistics.median(totals), "seconds_min": min(totals), "seconds_max": max(totals),
                         "build_share_median": statistics.median(
                             sum(leg["build_seconds"] for leg in log["legs"]) / max(1, sum(leg["build_seconds"] + leg["test_seconds"] for leg in log["legs"]))
                             for log in complete)}
    per_test = {}
    for log in complete:
        for name, values in log["tests"].items():
            per_test.setdefault(name, []).append(sum(values))
    ranked = sorted(((statistics.median(values), name) for name, values in per_test.items()), reverse=True)
    all_tests = sum(value for value, _ in ranked)
    out["tests_seconds_per_gate_median_sum"] = all_tests
    out["tests"] = [{"name": name, "seconds_per_gate_median": value, "share": value / all_tests if all_tests else 0.0}
                    for value, name in ranked[:top]]
    return out


def main(argv):
    paths = [a for a in argv if not a.startswith("--")]
    top = 15
    if "--top" in argv:
        top = int(argv[argv.index("--top") + 1])
        paths = [p for p in paths if p != str(top)]
    if not paths:
        print(__doc__)
        return 2
    summary = summarise(collect(paths), top)
    if "--json" in argv:
        print(json.dumps(summary, indent=2))
        return 0
    print("%d log(s) with legs; %d complete four-leg runs, %d of them green" % (summary["logs"], summary["complete_four_leg_runs"], summary["green"]))
    if not summary["per_leg"]:
        return 0
    gate = summary["whole_gate"]
    print("a whole gate: median %.1f min (%.1f to %.1f); the builds are %.0f %% of it at the median"
          % (gate["seconds_median"] / 60, gate["seconds_min"] / 60, gate["seconds_max"] / 60, 100 * gate["build_share_median"]))
    for key, leg in summary["per_leg"].items():
        print("  %-22s build median %5.0f s (max %5.0f), %4.0f steps (max %4.0f); tests median %4.0f s (max %4.0f), %3.0f run"
              % (key, leg["build_seconds_median"], leg["build_seconds_max"], leg["build_steps_median"], leg["build_steps_max"],
                 leg["test_seconds_median"], leg["test_seconds_max"], leg["tests_run_median"]))
    print("the tests that take the time, summed over a gate's four legs (median), of %.0f s in all:" % summary["tests_seconds_per_gate_median_sum"])
    for test in summary["tests"]:
        print("  %6.1f s  %4.1f %%  %s" % (test["seconds_per_gate_median"], 100 * test["share"], test["name"]))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
