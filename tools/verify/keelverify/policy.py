"""The verification levels, and the lowest one that is enough for a change (docs/VERIFICATION.md).

    0  static      the documentation, layering and script checks: nothing is compiled
    1  build       the affected programs, built incrementally on the development leg
    2  tests       the affected tests, run on the development leg
    3  subsystem   the affected tests on both compilers, and what the change's kind asks for besides
                   (a sanitizer run for concurrency and memory, the native run for platform code, ...)
    4  four legs   both compilers, Guarded and Release: everything built, the tests that the change
                   reaches run ("affected") or every test run ("all")
    5  release     level 4 over everything, the sanitizer leg, the SDK leg, the fuzz build, the ODR audit

Three questions are asked of a change, never one: what is enough to go on working ("work"), what a landing on
the shared branch needs ("land"), and what a release needs ("release"). What "work" leaves for "land" is
written down as owed (ledger.py), so that a deferred check is a recorded debt and not a forgotten one.
"""
from . import graph

NAMES = {0: "static", 1: "build", 2: "tests", 3: "subsystem", 4: "four legs", 5: "release"}

# Above this share of all tests, "the tests a change reaches" is most of the suite: while working, only the
# changed components' own tests are run and the rest is owed to the landing.
WIDE = 0.35

# What a tag asks for beyond the affected tests, from level 3 up.
EXTRAS = {
    "concurrency": "sanitizer",        # the affected tests again under AddressSanitizer
    "memory": "sanitizer",
    "platform": "native",              # the platform suites run directly: under ctest their real-client cases skip
    "plugin-interface": "validators",  # the format validators on the example bundles
}

# A tag that makes "the tests it reaches" untrustworthy as a boundary: everything is verified at a landing.
EVERYTHING = {"foundation"}


class Plan:
    def __init__(self, intent):
        self.intent = intent
        self.level = 0
        self.scope = "affected"   # or "all"
        self.reasons = []
        self.tests = []           # names to run now
        self.affected = []        # every test the change reaches
        self.extras = []
        self.owed = []            # (level, scope, why): what this plan leaves for a later one
        self.static = True        # the level-0 checks run at every level

    def describe(self):
        lines = ["level %d (%s), scope %s, for %s" % (self.level, NAMES[self.level], self.scope, self.intent)]
        lines += ["  because " + reason for reason in self.reasons]
        if self.level >= 2:
            lines.append("  tests now: %d of %d reached" % (len(self.tests), len(self.affected)))
        if self.extras:
            lines.append("  besides: " + ", ".join(self.extras))
        for level, scope, why in self.owed:
            lines.append("  owed: level %d (%s), scope %s - %s" % (level, NAMES[level], scope, why))
        return "\n".join(lines)


def reached(change, tests, proxies=None, integration=True):
    """The tests a change can reach. A test that finds built tools by itself (ctest cannot say which) is
    reached when one of the tests the project names as its proxies is - the tests of the tools it uses - or,
    with none named, by any change to a compiled program. With `integration` False those are left out."""
    inputs = change.build_inputs()
    direct = [test for test in tests if any(graph.reaches(test, path) for path in inputs)]
    if not integration:
        return direct
    names = {test.name for test in direct}
    compiled = any(test.compiled for test in direct)
    for test in tests:
        if not test.uses_build or test.name in names:
            continue
        named = (proxies or {}).get(test.name)
        if (named is not None and names & set(named)) or (named is None and compiled):
            direct.append(test)
    return direct


def own(change, tests):
    """Of the reached tests, those that belong to a component the change is in."""
    components = {graph.component_of(path) for path in change.build_inputs()}
    return [test for test in tests if test.home in components and not test.uses_build
            and any(graph.reaches(test, path) for path in change.build_inputs())]


def decide(change, tests, intent="work", graph_ok=True, proxies=None):
    """The plan for a change. `tests` is graph.load()'s list; with graph_ok False (a tree that cannot say what
    its tests are made from) nothing can be scoped and the plan says so."""
    plan = Plan(intent)
    if intent == "release":
        plan.level, plan.scope = 5, "all"
        plan.reasons.append("a release is verified whole, whatever changed")
        plan.tests = [test.name for test in tests]
        plan.affected = list(plan.tests)
        plan.extras = ["sanitizer", "sdk", "fuzz-build", "odr", "validators"]
        return plan
    if not change.paths:
        plan.reasons.append("nothing differs from the base")
        return plan
    if change.only_docs():
        plan.reasons.append("only documents changed (%d): no compiler reads them" % len(change.paths))
        return plan

    affected = reached(change, tests, proxies) if graph_ok else list(tests)
    plan.affected = [test.name for test in affected]
    extras = sorted({EXTRAS[tag] for tag in change.tags if tag in EXTRAS})
    builds = "build" in change.kinds()
    whole = builds or not graph_ok or bool(change.tags & EVERYTHING)

    if intent == "land":
        plan.level = 4
        plan.extras = extras
        if whole:
            plan.scope = "all"
            plan.tests = [test.name for test in tests]
            if builds:
                plan.reasons.append("the build itself changed (%s): every target's inputs may have" % ", ".join(change.by_kind["build"][:3]))
            if not graph_ok:
                plan.reasons.append("the build tree cannot say what its tests are made from")
            if change.tags & EVERYTHING:
                plan.reasons.append("the change is in the foundation every module stands on")
        else:
            plan.tests = list(plan.affected)
            plan.reasons.append("a landing on the shared branch is built on all four legs; the change reaches %d of %d tests, "
                                "and the others' inputs are what they were at the base" % (len(affected), len(tests)))
        for tag in sorted(change.tags & set(EXTRAS)):
            plan.reasons.append("%s code changed: %s as well" % (tag, EXTRAS[tag]))
        return plan

    # intent == "work": the least that gives confidence to go on, with the rest written down as owed.
    mine = own(change, tests) if graph_ok else []
    share = len(affected) / max(1, len(tests))
    if builds:
        plan.level = 1
        plan.scope = "all"
        plan.reasons.append("the build itself changed: the development leg is configured and built whole")
        plan.tests = [test.name for test in mine]
        if plan.tests:
            plan.level = 2
        plan.owed.append((4, "all", "a build change reaches every target; the other legs and tests wait for the landing"))
        return plan
    if not affected:
        plan.level = 1
        plan.reasons.append("no test is made from the changed files: they are built and nothing is run")
        plan.owed.append((4, "affected", "the other three legs wait for the landing"))
        return plan
    plan.level = 2
    if share <= WIDE and not whole:
        plan.tests = [test.name for test in reached(change, tests, proxies, integration=False)]
        plan.reasons.append("the change reaches %d of %d tests: the %d made from the changed files are run"
                            % (len(affected), len(tests), len(plan.tests)))
    else:
        plan.tests = [test.name for test in mine] or plan.affected[:0]
        plan.reasons.append("the change reaches %d of %d tests, most of the suite: its own components' %d are run now"
                            % (len(affected), len(tests), len(plan.tests)))
    if not plan.tests:
        plan.level, plan.scope = 1, "all"
        plan.reasons.append("no test is at home in the changed components: the development leg is built whole and nothing is run")
    risky = sorted(change.tags & {"concurrency", "memory", "platform"})
    if risky:
        plan.level = 3
        plan.extras = sorted({EXTRAS[tag] for tag in risky})
        plan.reasons.append("%s code changed, where a passing test on one leg says least: %s now, not at the landing"
                            % (" and ".join(risky), ", ".join(plan.extras)))
    plan.owed.append((4, "all" if whole else "affected",
                      "the other legs%s wait for the landing" % ("" if len(plan.tests) == len(affected) else " and %d reached tests" % (len(affected) - len(plan.tests)))))
    return plan
