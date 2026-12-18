"""The command line (docs/VERIFICATION.md):

    verify.py init --root <dir>     remember where this worktree's build trees are
    verify.py machine --avoid 8,9   processors this machine's runs stay off (none: --avoid none)
    verify.py plan [--for work|land|release]    what would be verified, and why; nothing is run
    verify.py run  [--for work|land|release]    verify it
    verify.py land                  `run --for land`, then LAND OK or LAND REFUSED
    verify.py status                the last runs, and what is owed
    verify.py replay <commit>...    what each commit would have needed, against its parent (plans only)

Exit codes: 0 passed (or a plan was printed), 1 failed, 2 could not run, 3 invalidated, 4 landing refused.
"""
import argparse
import os
import sys

from . import changes, governor, graph, ledger as ledger_module, policy, runner, session


def _repo(path):
    return changes.git(path or os.getcwd(), "rev-parse", "--show-toplevel").strip()


def _exit_of(report):
    verdict = report.verdict()
    return {ledger_module.PASSED: 0, ledger_module.FAILED: 1, ledger_module.INVALIDATED: 3}.get(verdict, 1)


def command_init(args):
    repo = _repo(args.repo)
    book = ledger_module.Ledger(repo)
    book.set_root(repo, os.path.abspath(args.root))
    project = session.project_of(repo)
    print("build trees of %s: %s" % (repo, os.path.abspath(args.root)))
    for tree, config in project["legs"]:
        leg = runner.Leg(os.path.join(args.root, tree), config)
        print("  %-28s %s" % (leg.label, "configured" if leg.usable() else "NOT configured"))
    return 0


def command_machine(args):
    book = ledger_module.Ledger(_repo(args.repo))
    if args.avoid is not None:
        avoid = [] if args.avoid.lower() == "none" else sorted(int(piece) for piece in args.avoid.split(",") if piece.strip())
        book.set_machine("avoid_processors", avoid)
    machine = book.machine()
    usable = len(governor.allowed_processors(machine.get("avoid_processors")))
    state = governor.snapshot(book.directory)
    print(governor.describe(state, governor.jobs(state, usable), governor.jobs(state, usable, "test"), machine.get("avoid_processors")))
    return 0


def command_plan(args):
    report = session.run(_repo(args.repo), intent=args.intent, base=args.base, root=args.root, level=args.level, dry_run=True)
    print(report.plan.describe())
    if args.tests:
        for name in report.plan.tests:
            print("    " + name)
    return 0


def command_run(args):
    repo = _repo(args.repo)
    report = session.run(repo, intent=args.intent, base=args.base, root=args.root, level=args.level)
    print(report.text())
    return _exit_of(report)


def command_land(args):
    """A landing needs level 4 evidence for exactly the code that is being landed. It is looked for first:
    documents changed since a passing run change nothing a compiler reads, and the run stands."""
    repo = _repo(args.repo)
    book = ledger_module.Ledger(repo)
    project = session.project_of(repo)
    base = args.base or project["trusted_base"]
    if changes.git(repo, "status", "--porcelain").strip():
        print("LAND REFUSED: the tree has uncommitted changes; a landing is of a commit")
        return 4
    plan = session.run(repo, intent="land", base=base, root=args.root, dry_run=True).plan
    code = changes.code_fingerprint(changes.blob_ids(repo))
    found = book.verdict_for(code, 4, plan.scope, changes.merge_base(repo, base)) if plan.level >= 4 else None
    if found and not found.get("not_run"):
        print("level 4 evidence for this code exists: run %s at %s (%s, scope %s), commit %s"
              % (found["run"], found["at"], "passed", found["scope"], found.get("commit", "?")[:8]))
        static = session.run(repo, intent="land", base=base, root=args.root, only_static=True)
        if static.verdict() != ledger_module.PASSED or static.missing():
            print(static.text())
            print("LAND REFUSED: the code is proved, and a static check over the tree as it is now did not pass")
            return 4
        print("the static checks pass on the tree as it is now (%d, of which %d reused)"
              % (static.count(ledger_module.PASSED), static.count(ledger_module.PASSED, ledger_module.REUSED)))
        print("LAND OK: %s" % changes.git(repo, "rev-parse", "HEAD").strip())
        return 0
    report = session.run(repo, intent="land", base=base, root=args.root)
    print(report.text())
    if report.verdict() == ledger_module.PASSED and not report.missing():
        print("LAND OK: %s" % changes.git(repo, "rev-parse", "HEAD").strip())
        return 0
    print("LAND REFUSED: %d failed, %d not run, verdict %s" % (report.count(ledger_module.FAILED), report.missing(), report.verdict()))
    return 4


def command_status(args):
    repo = _repo(args.repo)
    book = ledger_module.Ledger(repo)
    runs = book.runs()[-args.last:]
    print("the last %d run(s) recorded in %s:" % (len(runs), book.directory))
    for record in runs:
        print("  %s  level %d %-9s %-8s %-11s passed %3d (reused %3d) failed %d not run %d  build %4.0f s tests %4.0f s  %s %s"
              % (record["at"], record["level"], record["scope"], record["intent"], record["verdict"].upper(), record["passed"],
                 record["reused"], record["failed"], record.get("not_run", 0), record["build_seconds"], record["test_seconds"],
                 record.get("branch", ""), record.get("commit", "")[:8]))
    owed = book.owed()
    if not owed:
        print("nothing is owed")
    for branch, entries in sorted(owed.items()):
        for entry in entries:
            print("OWED on %s since %s: level %d (%s), scope %s - %s" % (branch, entry["since"][:8], entry["level"], policy.NAMES[entry["level"]], entry["scope"], entry["why"]))
    return 0


def command_replay(args):
    """For each commit: the plan its change against its parent would have had, for working and for landing.
    Reads the build graph as it is now, so it is exact only for commits whose files still exist."""
    repo = _repo(args.repo)
    project = session.project_of(repo)
    root = args.root or ledger_module.Ledger(repo).root_of(repo)
    leg = runner.Leg(os.path.join(root, project["development_leg"][0]), project["development_leg"][1])
    tests = session.load_tests(project, leg)
    for commit in args.commits:
        listing = changes.git(repo, "diff", "--name-status", "--no-renames", commit + "~1", commit)
        change = changes.Change({line.partition("\t")[2]: line[:1] for line in listing.splitlines() if "\t" in line})
        work = policy.decide(change, tests, "work")
        land = policy.decide(change, tests, "land")
        subject = changes.git(repo, "log", "-1", "--format=%s", commit).strip()[:70]
        print("%s %s" % (commit[:8], subject))
        print("    %d files (%s); work: level %d, %d tests; land: level %d scope %s, %d of %d tests%s"
              % (len(change.paths), ", ".join("%d %s" % (len(v), k) for k, v in sorted(change.by_kind.items())), work.level,
                 len(work.tests), land.level, land.scope, len(land.tests), len(tests),
                 ("; besides " + ", ".join(land.extras)) if land.extras else ""))
        if args.tests:
            print("    " + " ".join(land.tests))
    return 0


def main(argv=None):
    parser = argparse.ArgumentParser(prog="verify.py", description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--repo", default=None, help="the source tree (default: the one this is run in)")
    commands = parser.add_subparsers(dest="command", required=True)
    init = commands.add_parser("init")
    init.add_argument("--root", required=True)
    init.set_defaults(run=command_init)
    machine = commands.add_parser("machine")
    machine.add_argument("--avoid", default=None)
    machine.set_defaults(run=command_machine)
    for name, function in (("plan", command_plan), ("run", command_run), ("land", command_land)):
        sub = commands.add_parser(name)
        sub.add_argument("--for", dest="intent", choices=("work", "land", "release"), default="land" if name == "land" else "work")
        sub.add_argument("--base", default=None, help="the trusted base to compare with (default: the project's)")
        sub.add_argument("--root", default=None, help="where the build trees are (default: what init recorded)")
        sub.add_argument("--level", type=int, choices=range(0, 6), default=None, help="at least this level")
        sub.add_argument("--tests", action="store_true", help="list the tests")
        sub.set_defaults(run=function)
    status = commands.add_parser("status")
    status.add_argument("--last", type=int, default=10)
    status.set_defaults(run=command_status)
    replay = commands.add_parser("replay")
    replay.add_argument("commits", nargs="+")
    replay.add_argument("--root", default=None)
    replay.add_argument("--tests", action="store_true")
    replay.set_defaults(run=command_replay)
    args = parser.parse_args(argv)
    try:
        return args.run(args)
    except RuntimeError as error:
        print("verify: %s" % error, file=sys.stderr)
        return 2
