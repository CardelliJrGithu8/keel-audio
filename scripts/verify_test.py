#!/usr/bin/env python3
"""Tests of scripts/verify.py's decisions (tools/verify/keelverify): what a change reaches, which level is
chosen for it and why, when a recorded result may be reused, and what the governor allows. They run on made-up
graphs and a temporary ledger; the build trees themselves are exercised by every real run."""
import os
import sys
import tempfile
import unittest

sys.path.insert(0, os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "tools", "verify"))

from keelverify import changes, governor, graph, ledger, policy, runner, session  # noqa: E402


def make_test(name, closure=(), components=(), program=True, uses_build=False, watch=()):
    test = graph.Test(name, [name])
    test.program = ("Guarded/%s.exe" % name) if program else None
    test.closure = set(closure)
    test.components = set(components) | ({"keel/base"} if program else set())   # every program compiles the guard
    test.home = next(iter(components), "")
    test.uses_build = uses_build
    test.watch = set(watch)
    return test


def suite():
    """Six tests: two leaf modules, one on a shared header, a product, a script check and an integration test."""
    shared = "keel/base/include/keel/base/platform.hpp"
    return [
        make_test("keel_sampler_tests", ["keel/sampler/src/stream_sampler.cpp", shared], ["keel/sampler"]),
        make_test("keel_rt_tests", ["keel/rt/src/worker_pool.cpp", shared], ["keel/rt"]),
        make_test("keel_dsp_tests", ["keel/dsp/src/fft.cpp", shared], ["keel/dsp"]),
        make_test("product_tests", ["products/p/src/engine.cpp", "keel/dsp/src/fft.cpp", shared], ["products/p"]),
        make_test("keel_check_docs", ["scripts/check_docs.py"], [], program=False),
        make_test("keel_cli_tests", [], ["tools/keel"], program=False, uses_build=True, watch=["tools/keel/"]),
    ]


class GraphTests(unittest.TestCase):
    def test_deps_inputs_and_query_are_read_as_ninja_writes_them(self):
        deps = graph.parse_deps("CMakeFiles/a.dir/Guarded/x.cpp.obj: #deps 2, deps mtime 1 (VALID)\n    ../s/x.hpp\n    ../s/y.hpp\n\nb.obj: #deps 0\n")
        self.assertEqual(deps["CMakeFiles/a.dir/Guarded/x.cpp.obj"], ["../s/x.hpp", "../s/y.hpp"])
        self.assertEqual(deps["b.obj"], [])
        self.assertEqual(graph.parse_inputs('"C:\\s\\a.cpp"\nGuarded\\k.lib\n\n'), ["C:\\s\\a.cpp", "Guarded\\k.lib"])
        query = "Guarded\\t.exe:\n  input: LINK\n    CMakeFiles\\t.dir\\Guarded\\a.cpp.obj\n    | Guarded\\k.lib\n  outputs:\n    all\n"
        self.assertEqual(graph.parse_query_inputs(query), ["CMakeFiles\\t.dir\\Guarded\\a.cpp.obj", "Guarded\\k.lib"])

    def test_an_object_names_its_target_and_its_source(self):
        self.assertEqual(graph.source_of_object("CMakeFiles/keel_dsp.dir/Guarded/keel/dsp/src/fft.cpp.obj"), ("keel_dsp", "keel/dsp/src/fft.cpp"))
        self.assertEqual(graph.source_of_object("products/p/CMakeFiles/p_tests.dir/Guarded/__/__/keel/testing/main.cpp.obj"),
                         ("p_tests", "keel/testing/main.cpp"))
        self.assertEqual(graph.source_of_object("Guarded/k.lib"), (None, None))

    def test_components_and_reach(self):
        self.assertEqual(graph.component_of("keel/ui/widgets/src/a.cpp"), "keel/ui/widgets")
        self.assertEqual(graph.component_of("products/p/presets/a.json"), "products/p")
        self.assertEqual(graph.component_of("scripts/check_docs.py"), "")   # scripts stand alone
        self.assertEqual(graph.component_of("CMakeLists.txt"), "")
        tests = {test.name: test for test in suite()}
        self.assertTrue(graph.reaches(tests["product_tests"], "products/p/presets/a.json"))   # run-time data of its component
        self.assertTrue(graph.reaches(tests["keel_cli_tests"], "tools/keel/keelcli/cmd_new.py"))
        self.assertFalse(graph.reaches(tests["keel_sampler_tests"], "keel/rt/src/worker_pool.cpp"))
        self.assertFalse(graph.reaches(tests["keel_check_docs"], "scripts/other.py"))

    def test_a_configuration_that_was_never_built_is_not_taken_for_a_description(self):
        built = [{"name": "a", "command": [os.path.abspath("tree/Guarded/a.exe")]}, {"name": "b", "command": [sys.executable, "x.py"]}]
        self.assertTrue(graph.resolved(built))
        self.assertTrue(graph.resolved(built + [{"name": "c"}]))                              # a test with no command at all
        self.assertFalse(graph.resolved(built + [{"name": "d", "command": ["d_tests"]}]))     # ctest could not find its program

    def test_a_script_is_reached_through_what_it_imports(self):
        with tempfile.TemporaryDirectory() as root:
            os.makedirs(os.path.join(root, "scripts", "pkg"))
            for name, text in (("scripts/a_test.py", "import a\nfrom pkg import b\nimport os\n"), ("scripts/a.py", "import c\n"),
                               ("scripts/c.py", ""), ("scripts/pkg/__init__.py", ""), ("scripts/pkg/b.py", ""), ("scripts/z.py", "")):
                with open(os.path.join(root, name), "w") as handle:
                    handle.write(text)
            found = graph.python_imports(root, "scripts/a_test.py")
            self.assertEqual(found, {"scripts/a.py", "scripts/c.py", "scripts/pkg/__init__.py"})


class ChangeTests(unittest.TestCase):
    def test_kinds_and_tags(self):
        self.assertEqual(changes.kind_of("docs/adr/0001.md"), "doc")
        self.assertEqual(changes.kind_of("keel/dsp/README.md"), "doc")
        self.assertEqual(changes.kind_of("products/p/CMakeLists.txt"), "build")
        self.assertEqual(changes.kind_of("cmake/keel_module.cmake"), "build")
        self.assertEqual(changes.kind_of("keel/dsp/src/fft.cpp"), "code")
        self.assertEqual(changes.kind_of("scripts/gates.ps1"), "script")
        self.assertEqual(changes.kind_of("products/p/presets/a.json"), "data")
        self.assertIn("concurrency", changes.tags_of("keel/rt/src/worker_pool.cpp"))
        self.assertIn("foundation", changes.tags_of("keel/base/include/keel/base/platform.hpp"))
        self.assertIn("platform", changes.tags_of("keel/ui/platform/src/windows/win32_window.cpp"))
        self.assertEqual(changes.tags_of("keel/sampler/src/stream_sampler.cpp"), set())

    def test_a_fingerprint_is_its_inputs_and_nothing_else(self):
        ids = {"a.cpp": "1", "b.hpp": "2", "c.md": "3"}
        first = changes.fingerprint(["a.cpp", "b.hpp"], ids, "leg")
        self.assertEqual(first, changes.fingerprint(["b.hpp", "a.cpp"], dict(ids, **{"c.md": "9"}), "leg"))   # order, other files
        self.assertNotEqual(first, changes.fingerprint(["a.cpp", "b.hpp"], dict(ids, **{"b.hpp": "7"}), "leg"))  # one input's bytes
        self.assertNotEqual(first, changes.fingerprint(["a.cpp", "b.hpp"], ids, "other leg"))
        self.assertNotEqual(first, changes.fingerprint(["a.cpp"], ids, "leg"))
        self.assertEqual(changes.code_fingerprint(ids), changes.code_fingerprint(dict(ids, **{"c.md": "9"})))    # documents are not code
        self.assertNotEqual(changes.code_fingerprint(ids), changes.code_fingerprint(dict(ids, **{"a.cpp": "9"})))


class PolicyTests(unittest.TestCase):
    def plan(self, paths, intent="work", ok=True):
        return policy.decide(changes.Change({path: "M" for path in paths}), suite(), intent, ok)

    def test_documents_alone_need_nothing_compiled(self):
        for intent in ("work", "land"):
            plan = self.plan(["docs/adr/0001.md", "README.md"], intent)
            self.assertEqual((plan.level, plan.tests, plan.owed), (0, [], []))

    def test_a_leaf_change_runs_what_it_reaches_and_owes_the_other_legs(self):
        plan = self.plan(["keel/sampler/src/stream_sampler.cpp"])
        self.assertEqual((plan.level, plan.tests), (2, ["keel_sampler_tests"]))
        self.assertEqual([(level, scope) for level, scope, _ in plan.owed], [(4, "affected")])
        land = self.plan(["keel/sampler/src/stream_sampler.cpp"], "land")
        self.assertEqual((land.level, land.scope, sorted(land.tests)), (4, "affected", ["keel_cli_tests", "keel_sampler_tests"]))
        named = policy.decide(changes.Change({"keel/sampler/src/stream_sampler.cpp": "M"}), suite(), "land", True, {"keel_cli_tests": ["keel_dsp_tests"]})
        self.assertEqual(named.tests, ["keel_sampler_tests"])   # the tools it uses are not made from the sampler

    def test_a_wide_change_runs_its_own_tests_now_and_owes_the_rest(self):
        plan = self.plan(["keel/dsp/src/fft.cpp"])          # reaches dsp, the product and the integration test: 3 of 6
        self.assertEqual(plan.tests, ["keel_dsp_tests"])
        self.assertEqual(sorted(plan.affected), ["keel_cli_tests", "keel_dsp_tests", "product_tests"])
        self.assertEqual(plan.owed[0][:2], (4, "affected"))
        land = self.plan(["keel/dsp/src/fft.cpp"], "land")
        self.assertEqual(sorted(land.tests), ["keel_cli_tests", "keel_dsp_tests", "product_tests"])

    def test_risk_raises_the_level_at_once(self):
        plan = self.plan(["keel/rt/src/worker_pool.cpp"])
        self.assertEqual((plan.level, plan.extras), (3, ["sanitizer"]))
        self.assertEqual(self.plan(["keel/rt/src/worker_pool.cpp"], "land").extras, ["sanitizer"])

    def test_the_build_the_foundation_and_a_blind_tree_mean_everything(self):
        for paths in (["cmake/keel_module.cmake"], ["keel/base/include/keel/base/platform.hpp"]):
            land = self.plan(paths, "land")
            self.assertEqual((land.level, land.scope, len(land.tests)), (4, "all", 6))
        blind = self.plan(["keel/sampler/src/stream_sampler.cpp"], "land", ok=False)
        self.assertEqual((blind.level, blind.scope, len(blind.tests)), (4, "all", 6))
        base = self.plan(["keel/base/include/keel/base/platform.hpp"])
        self.assertEqual(base.tests, [])                    # nobody's home here: everything is owed, nothing pretends
        self.assertEqual(base.owed[0][:2], (4, "all"))
        work = self.plan(["cmake/keel_module.cmake"])
        self.assertEqual((work.level, work.scope, work.owed[0][:2]), (1, "all", (4, "all")))

    def test_nothing_and_a_release(self):
        self.assertEqual(self.plan([]).level, 0)
        release = self.plan(["docs/x.md"], "release")
        self.assertEqual((release.level, release.scope, len(release.tests)), (5, "all", 6))


class LedgerTests(unittest.TestCase):
    def setUp(self):
        self.folder = tempfile.TemporaryDirectory()
        self.book = ledger.Ledger("unused", self.folder.name)

    def tearDown(self):
        self.folder.cleanup()

    def test_a_pass_is_evidence_for_its_inputs_only(self):
        self.book.record_test("leg", "t", "aaa", ledger.PASSED, 1.5, "r1")
        self.assertIsNotNone(self.book.passed_before("leg", "t", "aaa"))
        self.assertIsNone(self.book.passed_before("leg", "t", "bbb"))        # an input changed
        self.assertIsNone(self.book.passed_before("other leg", "t", "aaa"))
        self.assertIsNone(self.book.passed_before("leg", "u", "aaa"))
        fresh = ledger.Ledger("unused", self.folder.name)                     # read back from the file
        self.assertIsNotNone(fresh.passed_before("leg", "t", "aaa"))
        self.book.record_test("leg", "t", "aaa", ledger.FAILED, 1.5, "r2")   # the same inputs failed later
        self.assertIsNone(self.book.passed_before("leg", "t", "aaa"))
        self.assertIsNone(ledger.Ledger("unused", self.folder.name).passed_before("leg", "t", "aaa"))

    def test_a_verdict_covers_its_code_its_level_and_its_scope(self):
        self.book.record_run({"run": "r1", "verdict": ledger.PASSED, "level": 4, "scope": "affected", "code": "c1", "base": "b1"})
        self.assertIsNotNone(self.book.verdict_for("c1", 4, "affected", "b1"))
        self.assertIsNone(self.book.verdict_for("c2", 4, "affected", "b1"))   # other code
        self.assertIsNone(self.book.verdict_for("c1", 5, "affected", "b1"))   # a higher level asked
        self.assertIsNone(self.book.verdict_for("c1", 4, "all", "b1"))        # every test asked
        self.assertIsNone(self.book.verdict_for("c1", 4, "affected", "b2"))   # planned against another base
        self.book.record_run({"run": "r2", "verdict": ledger.FAILED, "level": 4, "scope": "all", "code": "c3", "base": "b1"})
        self.assertIsNone(self.book.verdict_for("c3", 4, "all", "b1"))

    def test_what_is_owed_stays_until_a_run_that_covers_it(self):
        self.book.owe("work/x", 4, "affected", "the other legs", "abc")
        self.book.owe("work/x", 4, "affected", "the other legs", "abd")       # the same debt, not a second one
        self.assertEqual(len(self.book.owed("work/x")), 1)
        self.book.settle("work/x", 2, "affected")
        self.assertEqual(len(self.book.owed("work/x")), 1)                    # a level 2 run settles nothing at 4
        self.book.owe("work/x", 4, "all", "a build change", "abe")
        self.book.settle("work/x", 4, "affected")
        self.assertEqual([entry["scope"] for entry in self.book.owed("work/x")], ["all"])
        self.book.settle("work/x", 4, "all")
        self.assertEqual(self.book.owed(), {})


class GovernorAndRunnerTests(unittest.TestCase):
    def test_jobs_follow_the_machine(self):
        quiet = {"processors": 32, "cpu_busy": 0.05, "memory_free_gb": 40.0, "others": {}}
        self.assertEqual(governor.jobs(quiet, 30), 30)
        self.assertEqual(governor.jobs(dict(quiet, cpu_busy=0.75), 30), 8)                     # three quarters taken
        self.assertEqual(governor.jobs(dict(quiet, memory_free_gb=6.0), 30), 6)                # memory, not processors
        self.assertEqual(governor.jobs(dict(quiet, others={"ninja.exe": 2}), 30), 10)          # a third each
        self.assertLessEqual(governor.jobs(quiet, 30, "test"), 6)
        self.assertEqual(governor.jobs(dict(quiet, cpu_busy=0.99, memory_free_gb=0.5), 30), 2)  # never fewer than two
        self.assertTrue(governor.loaded(dict(quiet, others={"cl.exe": 3})))
        self.assertFalse(governor.loaded(quiet))
        self.assertEqual(len(governor.allowed_processors([8, 9])), (os.cpu_count() or 1) - sum(1 for i in (8, 9) if i < (os.cpu_count() or 1)))

    def test_ctest_results_are_read_as_ctest_wrote_them(self):
        with tempfile.TemporaryDirectory() as folder:
            path = os.path.join(folder, "j.xml")
            with open(path, "w") as handle:
                handle.write('<testsuite><testcase name="a" status="run" time="1.5"/><testcase name="b" status="fail" time="2">'
                             '<failure message="x"/></testcase><testcase name="c" status="notrun" time="0"/>'
                             '<testcase name="d" status="notrun" time="0.1"><skipped message="SKIP_RETURN_CODE=77"/></testcase></testsuite>')
            # c was not run: it is absent. d ran and said it does not apply: neither passed nor failed.
            self.assertEqual(runner.read_junit(path), {"a": (True, 1.5), "b": (False, 2.0), "d": (None, 0.0)})
            self.assertEqual(runner.read_junit(os.path.join(folder, "missing.xml")), {})
        self.assertEqual(runner.target_names(["b/y.exe", "a/x.exe"]), "a\\x.exe b\\y.exe")
        self.assertEqual(runner.target_names(["a/x.exe", "plugins/Keel Metadata.vst3"]), "")   # a space: everything
        self.assertEqual(runner.target_names(["a/x.exe", "plugins/Ω.vst3"]), "")         # not ASCII: everything
        self.assertEqual(runner.target_names(None), "")
        pieces = list(runner._pieces(["t%04d" % i + "x" * 95 for i in range(130)]))
        self.assertGreater(len(pieces), 1)
        self.assertEqual(sum(len(piece) for piece in pieces), 130)

    def test_a_report_says_one_of_five_things(self):
        report = session.Report(policy.Plan("work"))
        report.add("leg", "a", ledger.PASSED, "ran", 1.0)
        report.add("leg", "b", ledger.PASSED, ledger.REUSED)
        report.add("-", "level 4", ledger.DEFERRED, "the other legs")
        self.assertEqual(report.verdict(), ledger.PASSED)
        report.add("leg", "c", ledger.NOT_RUN, "ctest reported nothing for it")
        self.assertEqual((report.verdict(), report.count(ledger.NOT_RUN)), (ledger.PASSED, 1))   # passed, and NOT complete
        self.assertEqual(report.missing(), 1)
        report.add("leg", "s", ledger.NOT_RUN, session.SKIPPED)
        self.assertEqual((report.count(ledger.NOT_RUN), report.missing()), (2, 1))   # said, and not held against the run
        report.add("leg", "d", ledger.FAILED)
        self.assertEqual(report.verdict(), ledger.FAILED)
        report.add("-", "the whole run", ledger.INVALIDATED)
        self.assertEqual(report.verdict(), ledger.INVALIDATED)
        self.assertIn("not run 2", report.text())


if __name__ == "__main__":
    unittest.main(verbosity=1)
