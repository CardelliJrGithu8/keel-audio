"""One verification run: the plan carried out leg by leg, every result written to the ledger, and a report
that says of each check exactly one of: passed, failed, not run, deferred, invalidated.
"""
import json
import os
import threading
import time

from . import changes, governor, graph, ledger as ledger_module, policy, runner

DEFAULT_PROJECT = {
    "trusted_base": "main",
    "env_wrapper": "",
    "legs": [["build", "Release"]],
    "development_leg": ["build", "Release"],
    "subsystem_legs": [["build", "Release"]],
    "static": {"always": [], "doc": []},
    "extras": {},
}


def project_of(repo):
    """The project's own description of its legs and checks, or the defaults for a tree that has none."""
    project = dict(DEFAULT_PROJECT)
    for name in (".keel-verify.json", os.path.join("tools", "verify", "project.json")):
        path = os.path.join(repo, name)
        if os.path.exists(path):
            with open(path, "r", encoding="utf-8") as handle:
                project.update(json.load(handle))
            break
    return project


# What a check reads besides what the build system knows of: the documents, for the documentation checks.
# Filled by run() for the tests the project names under static.doc, so that a changed document reruns them.
READS = {}
# A test that ran and declared itself not applicable on a leg (ctest's skip return code). It is reported as not
# run, never as passed, and it is the one kind of "not run" that does not leave a verification incomplete.
SKIPPED = "it skipped itself: not applicable on this leg"
# What a fingerprint is made of. Raised whenever that changes, so that evidence recorded under an older
# scheme is never matched: on 2026-11-25 scheme 1 could fingerprint a test of a never-built leg without its sources.
SCHEME = "scheme 2"


def load_tests(project, leg):
    """graph.load, plus what the project knows that the build system cannot: directories a test reads that
    its command line does not name (`watch` in the project's description)."""
    tests = graph.load(leg.tree, leg.config)
    for test in tests:
        for directory in project.get("watch", {}).get(test.name, []):
            test.watch.add(directory.rstrip("/") + "/")
            test.home = test.home or graph.component_of(directory.rstrip("/") + "/x")
    return tests


class Report:
    def __init__(self, plan):
        self.plan = plan
        self.lines = []          # (leg, check, status, how, seconds)
        self.notes = []
        self.seconds = {"build": 0.0, "test": 0.0}
        self.started = time.time()
        self.peak = {}           # the busiest the machine was, and the least memory it had free, while this ran
        self._watching = None

    def watch(self, on):
        """Samples the machine every few seconds while a run is in progress, for the report and the ledger."""
        if not on:
            if self._watching is not None:
                self._watching.set()
            return
        self._watching = threading.Event()

        def sample(stop=self._watching):
            while not stop.wait(3.0):
                state = governor.snapshot(sample_seconds=0.5)
                if state["cpu_busy"] is not None:
                    self.peak["cpu_busy"] = max(self.peak.get("cpu_busy", 0.0), state["cpu_busy"])
                if state["memory_free_gb"] is not None:
                    self.peak["memory_free_gb"] = min(self.peak.get("memory_free_gb", 1e9), state["memory_free_gb"])

        threading.Thread(target=sample, daemon=True).start()

    def add(self, leg, check, status, how="", seconds=0.0):
        self.lines.append((leg, check, status, how, seconds))

    def count(self, status, how=None):
        return sum(1 for line in self.lines if line[2] == status and (how is None or line[3] == how))

    def missing(self):
        """Checks that were wanted and did not run, apart from tests that declared themselves not applicable."""
        return sum(1 for line in self.lines if line[2] == ledger_module.NOT_RUN and line[3] != SKIPPED)

    def verdict(self):
        if self.count(ledger_module.INVALIDATED):
            return ledger_module.INVALIDATED
        if self.count(ledger_module.FAILED):
            return ledger_module.FAILED
        return ledger_module.PASSED

    def text(self):
        out = [self.plan.describe()]
        out += ["  " + note for note in self.notes]
        ran = sum(1 for line in self.lines if line[2] == ledger_module.PASSED and line[3] in ("ran", "alone"))
        out.append("  passed %d (run now %d, reused from identical inputs %d); failed %d; not run %d; deferred %d; invalidated %d"
                   % (self.count(ledger_module.PASSED), ran, self.count(ledger_module.PASSED, ledger_module.REUSED),
                      self.count(ledger_module.FAILED), self.count(ledger_module.NOT_RUN),
                      self.count(ledger_module.DEFERRED), self.count(ledger_module.INVALIDATED)))
        for leg, check, status, how, _ in self.lines:
            if status != ledger_module.PASSED or how == "alone":
                out.append("    %-12s %-20s %s%s" % (status.upper(), leg, check, (" - " + how) if how else ""))
        out.append("  time: build %.0f s, tests %.0f s, whole run %.0f s" % (self.seconds["build"], self.seconds["test"], time.time() - self.started))
        if self.peak.get("cpu_busy") is not None:
            out.append("  machine while it ran: at most %d %% of the processors busy, at least %.0f GB of memory free"
                       % (round(100 * self.peak["cpu_busy"]), self.peak.get("memory_free_gb") or 0.0))
        out.append("VERIFY level %d (%s, scope %s): %s" % (self.plan.level, policy.NAMES[self.plan.level], self.plan.scope, self.verdict().upper()))
        return "\n".join(out)


def _legs(project, root, plan):
    if plan.level >= 4:
        chosen = project["legs"]
    elif plan.level == 3:
        chosen = project["subsystem_legs"]
    else:
        chosen = [project["development_leg"]]
    return [runner.Leg(os.path.join(root, tree), config) for tree, config in chosen]


def _run_leg(project, leg, plan, names, ids, build_print, book, report, run_id, wrapper, log, scratch, state, usable, serial):
    """Builds and tests one leg. `names` is the tests to verify there (None: all of them)."""
    if not leg.usable():
        report.add(leg.label, "the leg", ledger_module.NOT_RUN, "its build tree is not configured (or its path has a space)")
        return
    build_jobs = governor.jobs(state, usable, "build")
    test_jobs = 1 if serial else governor.jobs(state, usable, "test")
    tests = {test.name: test for test in load_tests(project, leg)}
    wanted = [tests[name] for name in (names if names is not None else tests) if name in tests]
    unbuilt = leg.config in leg.tree.unbuilt   # nothing can be scoped on a leg that was never built
    whole = plan.level >= 4 or plan.scope == "all" or unbuilt
    outputs = None if whole else sorted({o for test in wanted for o in test.outputs()})
    if whole or outputs:
        code, seconds, steps = runner.build(leg, outputs, build_jobs, wrapper, log)
        report.seconds["build"] += seconds
        if code != 0:
            report.add(leg.label, "build", ledger_module.FAILED, "exit %d, see %s" % (code, log), seconds)
            for test in wanted:
                report.add(leg.label, test.name, ledger_module.NOT_RUN, "the build failed")
            return
        report.add(leg.label, "build", ledger_module.PASSED, "ran", seconds)
        report.notes.append("%s: built in %.0f s (%d steps, %d jobs)" % (leg.label, seconds, steps, build_jobs))
        if steps or unbuilt:
            tests = {test.name: test for test in load_tests(project, leg)}  # what the compiler says now
            wanted = [tests[test.name] for test in wanted if test.name in tests]
    identity = leg.identity()
    prints, to_run = {}, []
    for test in wanted:
        inputs = runner.inputs_of(test, ids)
        prints[test.name] = changes.fingerprint(inputs, ids, identity, build_print, changes.code_fingerprint(ids) if test.uses_build else "",
                                                READS.get(test.name, ""), SCHEME)
        before = book.passed_before(identity, test.name, prints[test.name])
        if before:
            report.add(leg.label, test.name, ledger_module.PASSED, ledger_module.REUSED, 0.0)
        else:
            to_run.append(test.name)
    if not to_run:
        return
    started = time.time()
    results, seconds = runner.run_tests(leg, to_run, test_jobs, wrapper, log, scratch)
    report.seconds["test"] += seconds
    busy = governor.loaded(state) or test_jobs > 1
    for name in to_run:
        if name not in results:
            report.add(leg.label, name, ledger_module.NOT_RUN, "ctest reported nothing for it")
            continue
        passed, took = results[name]
        if passed is None:
            report.add(leg.label, name, ledger_module.NOT_RUN, SKIPPED)
            continue
        how = "ran"
        if not passed and busy:
            again, _ = runner.run_tests(leg, [name], 1, wrapper, log, scratch)   # once more, alone
            if again.get(name, (False, 0.0))[0]:
                passed, how = True, "alone"
                report.notes.append("%s: %s failed beside other work and passed alone - the machine's, not the code's, as far as one rerun can say" % (leg.label, name))
        if not passed:
            errors = governor.hardware_errors_since(started)
            if errors:
                report.notes.append("%s: %d corrected processor errors were logged while %s ran: suspect the machine before the code" % (leg.label, errors, name))
        status = ledger_module.PASSED if passed else ledger_module.FAILED
        book.record_test(identity, name, prints[name], status, took, run_id, "" if how == "ran" else how)
        report.add(leg.label, name, status, how, took)


def run(repo, intent="work", base=None, root=None, level=None, dry_run=False, out=print, only_static=False):
    """Plans and carries out one verification. Returns the Report (its verdict() is what a caller reads)."""
    project = project_of(repo)
    book = ledger_module.Ledger(repo)
    base = base or project["trusted_base"]
    root = root or book.root_of(repo) or os.environ.get("KEEL_VERIFY_ROOT", "")
    change = changes.Change(changes.changed_since(repo, base))
    development = runner.Leg(os.path.join(root, project["development_leg"][0]), project["development_leg"][1]) if root else None
    graph_ok, tests = False, []
    if development is not None and development.usable():
        try:
            tests = load_tests(project, development)
            graph_ok = True
        except RuntimeError as error:
            out("the build tree cannot describe its tests: %s" % error)
    plan = policy.decide(change, tests, intent, graph_ok, project.get("proxies"))
    if level is not None and level > plan.level:
        plan.level = level
        plan.reasons.append("level %d was asked for" % level)
        if level >= 4 and not plan.tests:
            plan.tests = list(plan.affected)
    if only_static:
        # The code is already proved at the level asked (the caller found the evidence): what is left is what
        # no fingerprint of code covers - the documents - and the checks that read the tree without compiling it.
        plan.level, plan.tests, plan.extras, plan.owed = 0, [], [], []
        plan.reasons.append("the code is covered by recorded evidence: only the static checks are run")
    report = Report(plan)
    if dry_run:
        return report
    machine = book.machine()
    usable = governor.stay_off(machine.get("avoid_processors"))
    state = governor.snapshot(root or repo)
    report.notes.append(governor.describe(state, governor.jobs(state, usable), governor.jobs(state, usable, "test"), machine.get("avoid_processors")))
    ids = changes.blob_ids(repo)
    code_before = changes.code_fingerprint(ids)
    build_print = changes.fingerprint([p for p in ids if changes.kind_of(p) == "build"], ids, "build")
    documents = changes.fingerprint([p for p in ids if changes.kind_of(p) == "doc"], ids, "documents")
    READS.clear()
    READS.update({name: documents for name in project["static"].get("doc", [])})
    run_id = time.strftime("%Y%m%d-%H%M%S") + "-%d" % os.getpid()
    scratch = os.path.join(root or repo, "verify")
    wrapper = project["env_wrapper"] if project["env_wrapper"] and os.path.exists(os.path.join(repo, project["env_wrapper"])) else ""
    if root:
        os.makedirs(scratch, exist_ok=True)
    log = os.path.join(scratch, "verify-%s.log" % run_id)
    # Level 0, at every level: the checks that read the tree and compile nothing.
    static = set()
    if change.paths and "doc" in change.kinds():
        static |= set(project["static"].get("doc", []))
    if change.paths and not change.only_docs():
        static |= set(project["static"].get("always", []))
    if only_static:
        static = set(project["static"].get("always", [])) | set(project["static"].get("doc", []))
    legs = _legs(project, root, plan) if root else []
    report.watch(True)
    if plan.level == 0 and static and development is not None and development.usable():
        _run_leg(project, development, plan, sorted(static), ids, build_print, book, report, run_id, wrapper, log, scratch, state, usable, True)
    elif plan.level == 0 and static:
        for name in sorted(static):
            report.add("-", name, ledger_module.NOT_RUN, "no configured build tree to run it from")
    for leg in (legs if plan.level >= 1 else []):
        names = None if (plan.scope == "all" and plan.level >= 4) else sorted(set(plan.tests) | static)
        _run_leg(project, leg, plan, names, ids, build_print, book, report, run_id, wrapper, log, scratch, state, usable, plan.level >= 4)
    for extra in plan.extras:
        _extra(extra, project, root, plan, ids, build_print, book, report, run_id, wrapper, log, scratch, state, usable, code_before, repo)
    for owed_level, owed_scope, why in plan.owed:
        report.add("-", "level %d (%s), scope %s" % (owed_level, policy.NAMES[owed_level], owed_scope), ledger_module.DEFERRED, why)
    if changes.code_fingerprint(changes.blob_ids(repo)) != code_before:
        report.add("-", "the whole run", ledger_module.INVALIDATED, "a source file changed while it ran: the legs did not test one tree")
    report.watch(False)
    _close(repo, book, plan, report, run_id, code_before, base, change, log)
    return report


def _extra(name, project, root, plan, ids, build_print, book, report, run_id, wrapper, log, scratch, state, usable, code, repo):
    spec = project["extras"].get(name)
    if not spec or not root:
        report.add("-", name, ledger_module.NOT_RUN, "this project does not say how to run it")
        return
    if "leg" in spec:
        leg = runner.Leg(os.path.join(root, spec["leg"][0]), spec["leg"][1], label=name)
        saved = os.environ.get("PATH", "")
        os.environ["PATH"] = os.pathsep.join(spec.get("path", []) + [saved])
        try:
            names = None if plan.scope == "all" else sorted(plan.tests)
            _run_leg(project, leg, plan, names, ids, build_print, book, report, run_id, wrapper, log, scratch, state, usable, True)
        finally:
            os.environ["PATH"] = saved
        return
    identity = "extra:" + name
    if book.passed_before(identity, name, code):
        report.add(name, name, ledger_module.PASSED, ledger_module.REUSED)
        return
    command = spec["command"].format(root=root, source=repo)
    exit_code, seconds = runner._shell(repo, wrapper, command, log)
    status = ledger_module.PASSED if exit_code == 0 else ledger_module.FAILED
    book.record_test(identity, name, code, status, seconds, run_id)
    report.seconds["test"] += seconds
    report.add(name, name, status, "ran" if exit_code == 0 else "exit %d, see %s" % (exit_code, log), seconds)


def _close(repo, book, plan, report, run_id, code, base, change, log):
    branch = changes.git(repo, "rev-parse", "--abbrev-ref", "HEAD").strip()
    commit = changes.git(repo, "rev-parse", "HEAD").strip()
    verdict = report.verdict()
    incomplete = report.missing()
    book.record_run({"run": run_id, "intent": plan.intent, "level": plan.level, "scope": plan.scope, "verdict": verdict,
                     "code": code, "base": changes.merge_base(repo, base), "branch": branch, "commit": commit,
                     "dirty": bool(changes.git(repo, "status", "--porcelain").strip()), "not_run": incomplete,
                     "passed": report.count(ledger_module.PASSED), "reused": report.count(ledger_module.PASSED, ledger_module.REUSED),
                     "failed": report.count(ledger_module.FAILED), "build_seconds": round(report.seconds["build"], 1),
                     "test_seconds": round(report.seconds["test"], 1), "seconds": round(time.time() - report.started, 1),
                     "changed": len(change.paths), "reasons": plan.reasons, "log": log,
                     "peak_cpu_busy": report.peak.get("cpu_busy"), "least_memory_free_gb": report.peak.get("memory_free_gb")})
    if verdict == ledger_module.PASSED and not incomplete:
        book.settle(branch, plan.level, plan.scope)
    for owed_level, owed_scope, why in plan.owed:
        book.owe(branch, owed_level, owed_scope, why, commit)
