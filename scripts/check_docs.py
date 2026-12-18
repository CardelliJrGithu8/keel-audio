#!/usr/bin/env python3
"""Fails when a document that describes the CURRENT state disclaims something the repository has.

The failure this exists to stop is specific and it happened: STATE.md's processor row ended
"Not yet: Editor hooks (M6)" while M6 had long since shipped the UI, its CLAP row said
"Not yet: ... thread pool (M10)" in the same breath as describing the M10 thread pool, and its
presets row said "Not yet: ... IProgramListData" after M47 implemented it. A reader cannot tell a
real gap from a stale sentence, so every genuine gap in the file loses its value too.

Four rules, all narrow on purpose. A documentation check with false positives gets switched off.

  A. A "not yet"/"deferred" clause that names a milestone (M6), where a commit titled "M6:" is in
     the history, is stale. Milestones with no commit - M11 and M14 today - are real future work and
     are left alone. Git is the truth here: no list to keep up to date.

  B. A "not yet"/"deferred" clause that names, in backticks, something shaped like a plug-in format
     interface (IUnitInfo, IProgramListData, clap.thread-pool) which appears in the adapter sources
     is stale. The shape test keeps ordinary types out of it: `simd::Vec` in "Not yet: `simd::Vec`
     in hot loops" is a type Keel obviously has, and the sentence is about where it is used.

  C. Every ADR file under docs/adr/ is linked from the index, docs/adr/README.md, and every link there
     names a file that exists. STATE.md's own ADR list had fallen sixteen records behind before anyone
     noticed (2026-09-16); the index is where the records are listed, so it is the one that is checked.
     A withdrawn range written without links (0039-0046) is not a file and is left alone.

  D. A commit hash any document in the repository cites is still reachable - from a branch or from a
     tag, and not merely from another worktree's detached HEAD (the gate leaves one per session) -
     which is why tagging a run's revision keeps that record valid however its branch moves. A rebase keeps a
     commit's subject and changes its hash, and the old hash keeps resolving until git collects it, so
     a dead citation shows no symptom: on 2026-09-18 High Wired Nerves found 29 of the 55 hashes their
     documents cited already orphaned, and this repository had 16 more. A token that resolves to no
     commit (a DOI, a patent number, a file fingerprint) is left alone; imported trees and the files in
     RULE_D_EXEMPT, each named with its reason, are skipped. Repairing a dead citation means finding the
     commit with the same subject - `git log main -1 --fixed-strings --grep=<subject>`, and note
     --fixed-strings: a subject escaped for another language's regex matches nothing and reports the
     successor as missing, which is how the first survey told two sessions their work had been squashed.
     That repair assumes subjects are unique, which nothing enforces: 205 of 205 were distinct on main
     on 2026-09-18, by practice rather than by rule, so check what the search returned. A run record
     avoids the question entirely by tagging its revision - UnReal Reverb's `run/*` tags do this, and a
     tag keeps a commit reachable even when no branch contains it (verified, not assumed).

Usage: check_docs.py --root <repo> [--files a.md b.md ...]
Exit codes: 0 clean, 1 contradictions found, 2 the check could not run.
"""
import argparse
import pathlib
import re
import subprocess
import sys

# The documents that promise to describe the current state. History belongs in ROADMAP.md and
# CHANGELOG.md, which are deliberately not listed: a milestone entry SHOULD say what it deferred.
CURRENT_STATE_DOCS = [
    "STATE.md",
    "README.md",
    "docs/PARITY.md",
    "docs/PLUGIN_FORMATS.md",
    "docs/TESTING.md",
    # Added 2026-09-16, after a survey found these references naming code that does not exist.
    "docs/ARCHITECTURE.md",
    "docs/REALTIME_SAFETY.md",
    "docs/CODING_STANDARD.md",
    "docs/DEPENDENCIES.md",
    "docs/EXTERNAL_REVIEW.md",
]

# Where an implemented host-format interface would appear.
ADAPTER_SOURCES = ["formats", "keel", "devices", "app"]

CLAUSE = re.compile(r"(?i)\b(?:not yet|deferred|remaining)\s*:\s*([^|\n]*)")
# A clause ends at its sentence or at the next milestone aside, not at the end of the table cell:
# a history paragraph is one long line and would otherwise swallow everything after it.
CLAUSE_END = re.compile(r"\.\s|;\s*\*\*|\.\*\*")
MILESTONE_IN_CLAUSE = re.compile(r"\bM(\d{1,3})\b")
BACKTICKED = re.compile(r"`([^`]+)`")
# A VST3/COM-style interface name, or a CLAP extension id.
FORMAT_INTERFACE = re.compile(r"^(?:I[A-Z][A-Za-z0-9]*|clap[._][a-z0-9._-]+)$")
ADR_FILE = re.compile(r"^\d{4}-[A-Za-z0-9-]+\.md$")
ADR_LINK = re.compile(r"\[(\d{4})\]\((\d{4}-[A-Za-z0-9-]+\.md)\)")
# Rule D. A cited hash: seven to forty hex digits standing alone - not inside a word, a path or a
# version - with at least one letter, so that a run of digits is a number. Product documents are
# named docs/<product>-<topic>.md by the role table in CLAUDE.md; framework documents are not.
CITED_HASH = re.compile(r"(?<![0-9A-Za-z_./-])([0-9a-f]{7,40})(?![0-9A-Za-z_])")
# Imported and vendored trees are not ours to keep accurate.
SKIPPED_TREES = ("legacy/", "third_party/")
# Files rule D does not apply to, each named with the reason, because an exclusion has to be
# declared and checked rather than left to a path rule that quietly widens (docs/CLAUDE_ARCHITECT_BRIEF.md
# §11). Both entries are meant to go: the first when that session repairs one token, the second never,
# because a document whose subject is dead hashes cannot satisfy a rule that forbids them - a check
# must not make the true document unwritable.
RULE_D_EXEMPT = {
    "docs/earthquake-research.md":
        "line 1442 cites a COLLISION commit a rebase replaced; its successor is 53c6a7b and the file "
        "belongs to the EARTHQUAKE session (docs/reviews/2026-09-18-cited-hashes.md)",
    "docs/reviews/2026-09-18-cited-hashes.md":
        "the record of that survey: the dead hashes and what replaced them are its content",
}


def completed_milestones(root: pathlib.Path) -> set[int] | None:
    """The milestones with a commit of their own, or None when there is no history to read."""
    try:
        log = subprocess.run(
            ["git", "-C", str(root), "log", "--format=%s"],
            capture_output=True, text=True, timeout=60, check=False,
        )
    except (OSError, subprocess.SubprocessError):
        return None
    if log.returncode != 0:
        return None
    # Subjects are not uniform: "M47:", "M6d:", "M10 complete:". A milestone split across parts
    # counts once its first part lands, which is what the parts mean. "WIP" does not count.
    subjects = (line for line in log.stdout.splitlines() if "WIP" not in line)
    return {int(m.group(1)) for m in (re.match(r"^M(\d{1,3})[a-z]?\b", line) for line in subjects) if m}


def run_git(root: pathlib.Path, *args: str, stdin: str | None = None) -> str | None:
    """Git's standard output, or None when git could not run or refused."""
    try:
        done = subprocess.run(["git", "-C", str(root), *args], input=stdin, capture_output=True, text=True,
                              timeout=60, check=False, errors="replace")
    except (OSError, subprocess.SubprocessError):
        return None
    return done.stdout if done.returncode == 0 else None


def checked_documents(root: pathlib.Path) -> list[str] | None:
    """Every Markdown file in the repository that rule D applies to - tracked or not yet added, since a
    note written and checked before `git add` passed this rule and then failed once committed.

    Product documents are included: they cite commits the same way and rot the same way, and COLLISION
    asked for its own to be guarded once it had cleaned them (2026-09-18). The coupling that buys is
    worth naming - a session that rebases its branch can kill a hash its documents cite, and that breaks
    every session's legs, not only its own. After a rebase, re-survey your own documents."""
    listed = run_git(root, "ls-files", "--cached", "--others", "--exclude-standard", "--", "*.md", "**/*.md")
    if listed is None:
        return None
    return sorted({name for name in listed.splitlines()
                   if name and not name.startswith(SKIPPED_TREES) and name not in RULE_D_EXEMPT})


def cited_hash_problems(root: pathlib.Path, names: list[str]) -> list[str] | None:
    """Rule D: one problem per cited commit that no branch contains; None when git could not answer."""
    cited: dict[str, list[str]] = {}
    for name in names:
        path = root / name
        if not path.is_file():
            continue
        for number, line in enumerate(path.read_text(encoding="utf-8", errors="replace").splitlines(), start=1):
            for match in CITED_HASH.finditer(line):
                # Every hex-shaped token goes to git, including one that is all digits. Requiring an
                # a-f looks like a cheap way to tell a hash from a number, and it exempted about one
                # commit in 27 - (10/16)^7 - from the rule entirely. git already answers the question
                # the heuristic was guessing at: a token that is not an object comes back "missing".
                cited.setdefault(match.group(1), []).append(f"{name}:{number}")
    if not cited:
        return []
    tokens = list(cited)
    # Two git calls for the whole set: what each token is, and which commits any ref still reaches.
    #
    # --single-worktree, and BEFORE --all: git applies its options in order, and after --all it does
    # nothing. Without it `--all` also counts every OTHER worktree's HEAD, and the four-leg gate's
    # -Worktree mode leaves one per session, detached at the last commit it gated - so after a rebase
    # the whole pre-rebase history stayed "reachable" and this rule went quiet at the one moment a
    # session runs it to see what the rebase broke. A Moment In Time found it on 2026-09-23, when
    # three orphaned citations passed; the same day 48 of Bad Memory's pre-rebase commits were held
    # alive by its gate tree alone. The message below says "no branch and no tag", and that is now
    # what is asked: a ref, or the HEAD of the checkout being checked.
    reachable = run_git(root, "rev-list", "--single-worktree", "--all")
    resolved = run_git(root, "cat-file", "--batch-check", stdin="\n".join(tokens) + "\n")
    if reachable is None or resolved is None:
        return None
    alive = set(reachable.split())
    problems: list[str] = []
    for token, answer in zip(tokens, resolved.splitlines()):
        fields = answer.split()
        # "<token> missing" is a DOI, a patent number or a fingerprint; a blob or tree prefix is not a citation.
        if len(fields) < 2 or fields[1] != "commit" or fields[0] in alive:
            continue
        subject = (run_git(root, "log", "-1", "--format=%s", fields[0]) or "").strip()
        problems.append(
            f"{', '.join(cited[token])}: cites commit {token} (\"{subject[:70]}\"), which nothing in this "
            f"repository still reaches - no branch and no tag. A rebase replaced it: find its successor with "
            f"`git log main -1 --fixed-strings --grep=<subject>` (--fixed-strings matters), or, for a run "
            f"record whose revision is its reproducibility key, tag the revision instead of repointing it"
        )
    return problems


def adapter_text(root: pathlib.Path) -> str:
    """Every line of the adapter and framework sources, for the "do we actually have it" question."""
    parts = []
    for directory in ADAPTER_SOURCES:
        base = root / directory
        if not base.is_dir():
            continue
        for path in base.rglob("*"):
            if path.suffix in (".cpp", ".hpp", ".h") and "third_party" not in path.parts:
                try:
                    parts.append(path.read_text(encoding="utf-8", errors="replace"))
                except OSError:
                    pass
    return "\n".join(parts)


def control_character_problems(name: str, body: str) -> list[str]:
    """Stray control characters, checked BEFORE anything splits the text into lines.

    Python's str.splitlines() breaks on 0x0b, 0x0c, 0x1c-0x1e, 0x85 and the Unicode separators as
    well as on newline, so every line-based check in this file - including the ones that report
    file:line - consumes such a character as a line break and never sees it. A document carrying a
    swallowed formfeed passed this script cleanly until today.

    It gets in through the repository's own documented trap: a backslash collapsing through the Bash
    tool turns the `\\f` of a Windows path into a formfeed. A Moment In Time found five of them in one
    day, two already committed, one of them inside the note they were writing about the trap - and
    their first scanner reported a clean tree because it iterated splitlines() too. An instrument
    hunting a character it already treats as whitespace.

    DEL and the C1 range (0x7f-0x9f) get in the same way, one step further on: a path's `\\2026`
    whose backslash survives into a Python string is an octal escape, so `Builds\\2026-10-01` becomes
    `Builds` + U+0082 + `6-10-01`. UnReal Reverb caught one in its research log on 2026-09-30 from
    Python's SyntaxWarning, after this check had passed the file because it stopped at 0x1f. A C1
    character has no business in a Markdown file, and 0x85 is one splitlines() breaks on as well.
    """
    hits = sorted(
        {character for character in body if (ord(character) < 32 and character not in "\n\t") or 0x7F <= ord(character) <= 0x9F}
    )
    if not hits:
        return []
    shown = ", ".join(f"0x{ord(character):02x}" for character in hits)
    return [
        f"{name}: control character(s) {shown} in the text. A backslash collapsing through a shell "
        f"turns a Windows path's \\f, \\v or \\b into one of the first kind, and a \\2... left in a "
        f"Python string into an octal escape of the second (0x80-0x9f). splitlines() treats several "
        f"of them as line breaks, so every line-based check here is blind to them."
    ]


def scan(name: str, body: str, done: set[int], sources: str) -> list[str]:
    """Every contradiction in one document."""
    problems: list[str] = control_character_problems(name, body)
    for number, line in enumerate(body.splitlines(), start=1):
        for clause in CLAUSE.finditer(line):
            text = CLAUSE_END.split(clause.group(1))[0]
            shown = text.strip()[:110]
            for hit in MILESTONE_IN_CLAUSE.finditer(text):
                milestone = int(hit.group(1))
                if milestone in done:
                    problems.append(
                        f"{name}:{number}: M{milestone} has shipped, but a current-state clause still "
                        f"names it as outstanding: \"{shown}\""
                    )
            for token in BACKTICKED.findall(text):
                token = token.strip()
                if FORMAT_INTERFACE.match(token) and re.search(
                    rf"(?<![A-Za-z0-9_]){re.escape(token)}(?![A-Za-z0-9_])", sources
                ):
                    problems.append(
                        f"{name}:{number}: `{token}` appears in the sources, but a current-state clause still "
                        f"names it as outstanding: \"{shown}\""
                    )
    return problems


def adr_index_problems(files: list[str], index: str) -> list[str]:
    """Rule C: every ADR file is linked from the index, and every link names a file that exists."""
    problems: list[str] = []
    linked: dict[str, int] = {}
    for number, line in enumerate(index.splitlines(), start=1):
        for link in ADR_LINK.finditer(line):
            linked.setdefault(link.group(2), number)
            if link.group(2)[:4] != link.group(1):
                problems.append(f"docs/adr/README.md:{number}: the link [{link.group(1)}] points at {link.group(2)}")
    for name in sorted(files):
        if ADR_FILE.match(name) and name not in linked:
            problems.append(f"docs/adr/{name}: not linked from docs/adr/README.md")
    for name, number in sorted(linked.items()):
        if name not in files:
            problems.append(f"docs/adr/README.md:{number}: links {name}, which does not exist")
    return problems


def selftest() -> int:
    """The check has to fail on a contradiction and pass on a real gap, or it proves nothing."""
    done = {6, 47}
    sources = "class Thing : public Vst::IProgramListData {};\nnamespace simd { struct Vec {}; }\n"
    cases = [
        ("a shipped milestone in a not-yet clause", "| x | Not yet: editor hooks (M6) |", 1),
        ("an unshipped milestone in a not-yet clause", "| x | Not yet: Cocoa (M11) |", 0),
        ("an implemented interface disclaimed", "| x | Not yet: sound packs, `IProgramListData` |", 1),
        ("an interface genuinely absent", "| x | Not yet: `IMidiLearn2`, keyswitches |", 0),
        ("an ordinary type is not an interface", "| x | Not yet: `simd::Vec` in hot loops |", 0),
        ("history after the sentence is not part of the clause", "Not yet: nothing. **M6** delivered the editor.", 0),
        ("a milestone aside ends the clause", "Not yet: voice info ; **M6**: the GUI", 0),
        # The character that a line-based scan cannot see, which is why it is injected here rather
        # than trusted: splitlines() treats it as a line break, so before the check above existed
        # this document read as two clean lines and passed.
        ("a formfeed from a collapsed backslash", "See scripts\x0cour_legs.ps1 for the runner.", 1),
        ("a vertical tab", "A path with \x0b in it.", 1),
        ("a tab and a newline are not control characters here", "A\tb\nc\n", 0),
        # The octal escape of 2026-09-30: `Builds\2026-10-01` read by Python as `Builds\202` + `6-10-01`.
        ("a C1 control from an octal escape in a path", "In `Builds\x826-10-01` the renders.", 1),
        ("DEL", "A path with \x7f in it.", 1),
        ("a next-line character, which splitlines() also breaks on", "One\x85two", 1),
        ("a no-break space and accented letters are text", "Caf\xe9, na\xefve,\xa0\xa9 \xff", 0),
    ]
    adr_cases = [
        ("an ADR file missing from the index", ["0001-a.md", "0002-b.md"], "| [0001](0001-a.md) | A |", 1),
        ("an index link to a file that does not exist", ["0001-a.md"], "| [0001](0001-a.md) |\n| [0002](0002-b.md) |", 1),
        ("a link whose text names another number", ["0001-a.md"], "| [0007](0001-a.md) | A |", 1),
        ("a withdrawn range written without links", ["0001-a.md"], "| [0001](0001-a.md) |\n| 0002–0003 | withdrawn |", 0),
    ]
    failures = 0
    for label, body, expected in cases:
        found = len(scan("sample", body, done, sources))
        if found != expected:
            print(f"check_docs selftest: {label}: expected {expected} problem(s), found {found}")
            failures += 1
    for label, files, index, expected in adr_cases:
        found = len(adr_index_problems(files, index))
        if found != expected:
            print(f"check_docs selftest: {label}: expected {expected} problem(s), found {found}")
            failures += 1
    extra = 0
    for label, case in (("cited-hash", selftest_cited_hashes), ("all-digit hash", selftest_digit_only_hash)):
        result = case()
        if result is None:
            print(f"check_docs selftest: the {label} case could not run here and was skipped")
        else:
            extra += 1
            failures += result
    if failures:
        return 1
    print(f"check_docs: selftest OK ({len(cases) + len(adr_cases) + extra} cases)")
    return 0


def selftest_digit_only_hash() -> int | None:
    """A commit whose short hash is all digits must still be checked.

    Rule D first skipped any token with no a-f in it, as a cheap way to tell a hash from a number.
    That exempted (10/16)^7 of commits - about one in 27 - and it surfaced as the case above failing
    roughly that often, on 2026-09-18 in one leg of four, saying only "expected one problem naming
    5980684, found []". A flaky test that cannot say why it flaked is a blind spot with an alarm on
    it. This case reaches the same state deliberately: amend until the short hash is all digits."""
    import tempfile
    identity = ["-c", "user.name=check_docs", "-c", "user.email=check_docs@example.invalid", "-c", "commit.gpgsign=false"]
    with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as scratch:
        root = pathlib.Path(scratch)
        if run_git(root, "init", "-q") is None:
            return None
        (root / "a.md").write_text("x\n", encoding="utf-8")
        if run_git(root, "add", "a.md") is None or run_git(root, *identity, "commit", "-q", "-m", "base") is None:
            return None
        digits = None
        for attempt in range(400):  # ~27 expected; 400 makes a spurious skip vanishingly unlikely
            if run_git(root, *identity, "commit", "-q", "--amend", "-m", f"attempt {attempt}") is None:
                return None
            short = (run_git(root, "rev-parse", "--short", "HEAD") or "").strip()
            if short.isdigit():
                digits = short
                break
        if digits is None:
            return None
        # One more amend orphans it, which is what a rebase does to a cited commit.
        if run_git(root, *identity, "commit", "-q", "--amend", "-m", "the commit that replaces it") is None:
            return None
        (root / "doc.md").write_text(f"the run at {digits}\n", encoding="utf-8")
        problems = cited_hash_problems(root, ["doc.md"])
    if problems is None:
        return None
    if len(problems) != 1 or digits not in problems[0]:
        print(f"check_docs selftest: an all-digit short hash ({digits}) must still be checked; found {problems}")
        return 1
    return 0


def selftest_cited_hashes() -> int | None:
    """Rule D against a scratch repository with one commit rewritten: the old hash still resolves,
    no branch contains it, and the check has to name it and nothing else. None without git."""
    import tempfile
    identity = ["-c", "user.name=check_docs", "-c", "user.email=check_docs@example.invalid", "-c", "commit.gpgsign=false"]
    with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as scratch:
        root = pathlib.Path(scratch)
        if run_git(root, "init", "-q") is None:
            return None

        def commit(text: str, subject: str) -> str | None:
            (root / "a.md").write_text(text, encoding="utf-8")
            if run_git(root, "add", "a.md") is None or run_git(root, *identity, "commit", "-q", "-m", subject) is None:
                return None
            short = run_git(root, "rev-parse", "--short", "HEAD")
            return short.strip() if short else None

        kept = commit("first\n", "first")
        dead = commit("second\n", "second")
        if kept is None or dead is None or run_git(root, *identity, "commit", "-q", "--amend", "-m", "second, rewritten") is None:
            return None
        (root / "doc.md").write_text(
            f"kept {kept}, dead {dead}, a DOI 10.1000/abcdef1, a number 1234567, a fingerprint 309400:6aad9099\n",
            encoding="utf-8")
        # The gate's case: another worktree left detached at the old commit, as -Worktree leaves its
        # gate tree. It must not keep the dead hash alive (A Moment In Time, 2026-09-23).
        with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as elsewhere:
            gate = pathlib.Path(elsewhere) / "gate-tree"
            if run_git(root, "worktree", "add", "-q", "--detach", str(gate), dead) is None:
                return None
            problems = cited_hash_problems(root, ["doc.md"])
            run_git(root, "worktree", "remove", "--force", str(gate))
    if problems is None:
        return None
    if len(problems) != 1 or dead not in problems[0] or kept in problems[0]:
        print(f"check_docs selftest: a rewritten commit's old hash: expected one problem naming {dead}, found {problems}")
        return 1
    return 0


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--root")
    parser.add_argument("--files", nargs="*", default=None)
    parser.add_argument("--selftest", action="store_true")
    parser.add_argument("--no-git", action="store_true",
                        help="a tree exported without its history: the two rules that read git are skipped, and said so")
    args = parser.parse_args()
    if args.selftest:
        return selftest()
    if args.root is None:
        print("check_docs: --root is required")
        return 2
    root = pathlib.Path(args.root)
    if not root.is_dir():
        print(f"check_docs: not a directory: {root}")
        return 2

    # A rule that could not run has not passed. Until 2026-11-11 a git that refused - a tree owned by
    # another account ("dubious ownership"), git missing from the test's PATH - turned the milestone rule
    # and the cited-hash rule off with a line of text and the script still returned 0: a green
    # keel_check_docs that had checked half of what it names. A tree exported without history says so
    # with --no-git, and the line it prints says which rules that left out.
    unanswered: list[str] = []
    done = None if args.no_git else completed_milestones(root)
    if done is None:
        if not args.no_git:
            unanswered.append("the milestone rule (A): git log could not be read")
        done = set()

    sources = adapter_text(root)
    problems: list[str] = []

    read = 0
    for name in args.files or CURRENT_STATE_DOCS:
        path = root / name
        if not path.is_file():
            continue
        read += 1
        problems += scan(name, path.read_text(encoding="utf-8", errors="replace"), done, sources)

    adr_dir = root / "docs" / "adr"
    if args.files is None and (adr_dir / "README.md").is_file():
        adr_files = [p.name for p in adr_dir.glob("*.md") if p.name != "README.md"]
        problems += adr_index_problems(adr_files, (adr_dir / "README.md").read_text(encoding="utf-8", errors="replace"))

    checked: list[str] = []
    if args.files is None and not args.no_git:
        listed = checked_documents(root)
        dead = cited_hash_problems(root, listed) if listed is not None else None
        if dead is None:
            unanswered.append("the cited-hash rule (D): git could not list the documents or resolve a hash")
        else:
            checked = listed or []
            problems += dead

    if problems:
        print("check_docs: documents contradict the repository:")
        for problem in sorted(set(problems)):
            print(f"  {problem}")
        print("\nSay what is true now: history goes to docs/ROADMAP.md or CHANGELOG.md, and a commit is cited by its current hash.")
        return 1
    if unanswered:
        print("check_docs: NOT RUN - git could not answer, so these rules did not run:")
        for rule in unanswered:
            print(f"  {rule}")
        print("\nRun it where `git -C <root> log` works, or pass --no-git for a tree exported without its history.")
        return 1
    exempt = f", {len(RULE_D_EXEMPT)} exempt" if checked else ""
    skipped = "; rules A and D skipped, --no-git" if args.no_git else ""
    print(f"check_docs: OK ({read} current-state documents read, {len(done)} shipped milestones, "
          f"the hashes cited in {len(checked)} documents{exempt}{skipped})")
    return 0


if __name__ == "__main__":
    sys.exit(main())
