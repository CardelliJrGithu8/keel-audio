#!/usr/bin/env python3
"""Writes CHANGELOG.md from the milestone commits.

Keel's history is already a changelog: every milestone lands as one commit whose subject says what
it delivered. Writing a second list by hand would only create something that can disagree with it,
which is the failure this milestone exists to stop. So the file is generated, and the commits stay
the single source.

Usage: changelog.py --root <repo> [--out CHANGELOG.md]
"""
import argparse
import pathlib
import re
import subprocess
import sys

MILESTONE = re.compile(r"^M(\d{1,3})([a-z]?)\b\s*(?:complete\s*)?[:\-]?\s*(.*)$")

HEADER = """# Changelog

Every milestone lands as one commit; this file is generated from those commits by
`scripts/changelog.py`, so it cannot disagree with the history. Newest first.

`STATE.md` describes the current state and nothing else. `docs/ROADMAP.md` holds the reasoning
behind each milestone, and `docs/ADVANCEMENT_PLAN.md` the ones not yet started.

"""


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--root", required=True)
    parser.add_argument("--out", default="CHANGELOG.md")
    args = parser.parse_args()
    root = pathlib.Path(args.root)
    try:
        log = subprocess.run(
            ["git", "-C", str(root), "log", "--date=short", "--format=%H%x1f%ad%x1f%s"],
            capture_output=True, text=True, timeout=120, check=False,
        )
    except (OSError, subprocess.SubprocessError) as error:
        print(f"changelog: {error}")
        return 2
    if log.returncode != 0:
        print("changelog: git log failed")
        return 2

    rows = []
    for line in log.stdout.splitlines():
        parts = line.split("\x1f")
        if len(parts) != 3 or "WIP" in parts[2]:
            continue
        commit, date, subject = parts
        match = MILESTONE.match(subject)
        if not match:
            continue
        number, part, title = match.group(1), match.group(2), match.group(3).strip()
        rows.append((int(number), part, date, commit[:7], title or subject))

    if not rows:
        print("changelog: no milestone commits found")
        return 2

    lines = [HEADER]
    for number, part, date, commit, title in rows:
        lines.append(f"## M{number}{part} — {date} (`{commit}`)\n\n{title}\n")
    out = root / args.out
    out.write_text("\n".join(lines), encoding="utf-8")
    print(f"changelog: wrote {out} ({len(rows)} milestone commits)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
