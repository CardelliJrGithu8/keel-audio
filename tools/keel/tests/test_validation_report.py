"""Evidence accounting, failures and timeouts; no external validator installation required."""
import contextlib
import io
import json
import os
import re
import subprocess
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch

from keelcli.common import CliError, sha256_of
from keelcli.main import build_parser
from keelcli.validation_report import Session, artifact, collect

SCHEMA = Path(__file__).resolve().parents[1] / "keelcli" / "validation-report.schema.json"


def options(path, *extra):
    return build_parser().parse_args(["validate", "keel.Gain", "--report", str(path), *extra])


def violation(value, schema, root, where="report"):
    """The first way `value` breaks `schema`, or None. Covers the subset of JSON Schema the report
    schema uses, with the standard library alone: a report can then be checked without a download."""
    if "$ref" in schema:
        return violation(value, root["$defs"][schema["$ref"].rsplit("/", 1)[-1]], root, where)
    if "anyOf" in schema:
        if all(violation(value, option, root, where) is not None for option in schema["anyOf"]):
            return f"{where}: matches no alternative"
        return None
    if "const" in schema and value != schema["const"]:
        return f"{where}: {value!r} is not {schema['const']!r}"
    if "enum" in schema and value not in schema["enum"]:
        return f"{where}: {value!r} is not one of {schema['enum']}"
    if "type" in schema:
        kinds = schema["type"] if isinstance(schema["type"], list) else [schema["type"]]
        simple = {"object": dict, "array": list, "string": str, "boolean": bool, "null": type(None)}

        def matches(kind):
            if kind in ("integer", "number"):
                allowed = int if kind == "integer" else (int, float)
                return isinstance(value, allowed) and not isinstance(value, bool)
            return isinstance(value, simple[kind])

        if not any(matches(kind) for kind in kinds):
            return f"{where}: {type(value).__name__} is not {kinds}"
    if isinstance(value, dict):
        missing = [key for key in schema.get("required", []) if key not in value]
        if missing:
            return f"{where}: missing {missing}"
        properties = schema.get("properties", {})
        extra = [key for key in value if key not in properties]
        if schema.get("additionalProperties") is False and extra:
            return f"{where}: unexpected {extra}"
        for key, item in value.items():
            if key in properties:
                problem = violation(item, properties[key], root, f"{where}.{key}")
                if problem:
                    return problem
    if isinstance(value, list) and "items" in schema:
        for index, item in enumerate(value):
            problem = violation(item, schema["items"], root, f"{where}[{index}]")
            if problem:
                return problem
    if isinstance(value, (int, float)) and not isinstance(value, bool):
        if value < schema.get("minimum", value) or value > schema.get("maximum", value):
            return f"{where}: {value} is outside its range"
    if isinstance(value, str) and "pattern" in schema and not re.search(schema["pattern"], value):
        return f"{where}: does not match {schema['pattern']}"
    return None


class Evidence(unittest.TestCase):
    def test_no_checks_and_failures_cannot_be_passes(self):
        with tempfile.TemporaryDirectory() as tmp, contextlib.redirect_stdout(io.StringIO()):
            session = Session(options(Path(tmp) / "empty"))
            session.record("metadata", "discovery", "pass", "setup only")
            session.record("clap", "format-validator", "skip", "not installed")
            self.assertEqual(session.finish(), 4)
            self.assertEqual(session.report["status"], "not-run")
            session.record("model", "simulated-host", "pass", "ran")
            self.assertEqual(session.finish(), 0)
            self.assertEqual(session.report["status"], "partial")
            session.record("vst3", "format-validator", "fail", "crashed")
            self.assertEqual(session.finish(), 4)
            saved = json.loads((session.directory / "report.json").read_text(encoding="utf-8"))
            self.assertEqual(saved["counts"], {"pass": 1, "fail": 1, "skip": 1})
            self.assertIn("real-daw", saved["unverified"])
            self.assertIn("format-adapter-lifecycle", saved["unverified"])
            with self.assertRaises(CliError):
                Session(options(session.directory))

    def test_subprocess_exit_three_is_failure_and_timeout_is_recorded(self):
        with tempfile.TemporaryDirectory() as tmp, contextlib.redirect_stdout(io.StringIO()):
            session = Session(options(Path(tmp) / "processes", "--timeout", "1"))
            # This step is about the exit code, not the timeout, and a fresh interpreter has to start,
            # print and exit inside whatever timeout it runs under: 1 s was not enough on a loaded
            # machine (EARTHQUAKE's gate, 2026-09-25, MSVC Guarded: exitCode None, the other three legs
            # green). It gets the same generous allowance as the timeout step below.
            session.timeout = 8
            step = session.execute("failure", "format-validator", [sys.executable, "-c", "print('failure detail'); exit(3)"])
            self.assertEqual(step["status"], "fail")
            self.assertEqual(step["exitCode"], 3)
            self.assertIn("failure detail", (session.directory / step["log"]).read_text())
            child_pid_file = session.directory / "child.pid"
            # Two interpreters must start and write the child's pid before the timeout: generous, so a
            # loaded machine (a parallel build beside the tests) does not turn this into a flake.
            session.timeout = 8
            parent = ("import subprocess, sys, time; from pathlib import Path; "
                      "child = subprocess.Popen([sys.executable, '-c', 'import time; time.sleep(30)']); "
                      "Path(sys.argv[1]).write_text(str(child.pid)); time.sleep(30)")
            step = session.execute("timeout", "simulated-host", [sys.executable, "-c", parent, child_pid_file])
            self.assertEqual(step["status"], "fail")
            self.assertIn("timed out", step["reason"])
            self.assertNotIn("cleanup failed", step["reason"])
            if os.name == "nt":
                child_pid = int(child_pid_file.read_text())
                listing = subprocess.run(["tasklist", "/FI", f"PID eq {child_pid}", "/NH"],
                                         capture_output=True, text=True, timeout=10)
                self.assertEqual(listing.returncode, 0, listing.stderr)
                self.assertNotIn(str(child_pid), listing.stdout, "validator child survived its wrapper timeout")
            self.assertEqual(session.finish(), 4)

    @unittest.skipUnless(os.name == "nt", "Windows taskkill failure accounting")
    def test_timeout_reports_denied_tree_cleanup(self):
        with tempfile.TemporaryDirectory() as tmp, contextlib.redirect_stdout(io.StringIO()):
            session = Session(options(Path(tmp) / "denied", "--timeout", "1"))
            denied = subprocess.CompletedProcess([], 1, stdout="", stderr="Access denied")
            # This fixture has no grandchildren: the direct-child fallback must still reap it.
            with patch("keelcli.validation_report.subprocess.run", return_value=denied):
                step = session.execute("timeout", "simulated-host",
                                       [sys.executable, "-c", "import time; time.sleep(30)"])
            self.assertEqual(step["status"], "fail")
            self.assertIn("timed out", step["reason"])
            self.assertIn("cleanup failed (children may remain)", step["reason"])
            self.assertIn("Access denied", step["reason"])
            self.assertEqual(session.finish(), 4)

    def test_directory_hashes_include_metadata_and_change_with_bytes(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            metadata = root / "Contents/Resources/moduleinfo.json"
            metadata.parent.mkdir(parents=True)
            metadata.write_bytes(b"{}")
            before = artifact(root)
            self.assertEqual(before["files"][0]["path"], "Contents/Resources/moduleinfo.json")
            self.assertEqual(before["files"][0]["sha256"], sha256_of(metadata))
            metadata.write_bytes(b"changed")
            self.assertNotEqual(before, artifact(root))

    def test_missing_bundles_fail_even_if_validators_are_absent(self):
        with tempfile.TemporaryDirectory() as tmp, contextlib.redirect_stdout(io.StringIO()):
            root = Path(tmp)
            args = options(root / "report", "--build-dir", str(root / "missing"), "--name", "Example", "--no-render")
            self.assertEqual(collect(args), 4)
            report = json.loads((root / "report/report.json").read_text())
            self.assertEqual(report["counts"], {"pass": 0, "fail": 2, "skip": 1})

    def test_unavailable_validators_are_skips_with_bundle_fingerprints(self):
        with tempfile.TemporaryDirectory() as tmp, contextlib.redirect_stdout(io.StringIO()):
            root = Path(tmp)
            plugins = root / "plugins/Guarded"
            plugins.mkdir(parents=True)
            (plugins / "Example.clap").write_bytes(b"fixture")
            (plugins / "Example.vst3").mkdir()
            (plugins / "Example.vst3/plugin.vst3").write_bytes(b"fixture")
            args = options(root / "report", "--build-dir", str(root), "--name", "Example", "--no-render")
            with patch("keelcli.validation_report.validator_path", return_value=None), patch.dict(os.environ, {}, clear=True):
                self.assertEqual(collect(args), 4)
            report = json.loads((root / "report/report.json").read_text())
            self.assertEqual(report["status"], "not-run")
            self.assertEqual(report["counts"]["skip"], 3)
            self.assertEqual(len(report["provenance"]["artifacts"]), 2)
            self.assertIn("clap-format-validator", report["unverified"])
            self.assertIn("vst3-format-validator", report["unverified"])

    def test_reports_match_the_schema(self):
        schema = json.loads(SCHEMA.read_text(encoding="utf-8"))
        with tempfile.TemporaryDirectory() as tmp, contextlib.redirect_stdout(io.StringIO()):
            root = Path(tmp)
            plugins = root / "plugins/Guarded"
            plugins.mkdir(parents=True)
            (plugins / "Example.clap").write_bytes(b"fixture")
            (plugins / "Example.vst3").mkdir()
            (plugins / "Example.vst3/plugin.vst3").write_bytes(b"fixture")
            args = options(root / "report", "--build-dir", str(root), "--name", "Example", "--no-render")
            with patch("keelcli.validation_report.validator_path", return_value=None), patch.dict(os.environ, {}, clear=True):
                collect(args)
            report = json.loads((root / "report/report.json").read_text(encoding="utf-8"))
            self.assertIsNone(violation(report, schema, schema))
            session = Session(options(root / "session"))
            session.record("model", "simulated-host", "pass", "ran", exitCode=0, elapsedSeconds=1.5)
            session.finish()
            self.assertIsNone(violation(session.report, schema, schema))
            # The checker must also refuse what the schema forbids, or the checks above prove nothing.
            session.report["steps"][0]["kind"] = "real-daw"
            self.assertIsNotNone(violation(session.report, schema, schema))
            session.report["steps"][0]["kind"] = "simulated-host"
            session.report["steps"][0]["unexpected"] = True
            self.assertIsNotNone(violation(session.report, schema, schema))

    def test_cli_rejects_invalid_cycle_and_timeout_limits(self):
        for flag, value in (("--cycles", "0"), ("--cycles", "10001"), ("--cycles", "abc"), ("--timeout", "-1")):
            with contextlib.redirect_stderr(io.StringIO()), self.assertRaises(SystemExit) as raised:
                options(Path("unused"), flag, value)
            self.assertEqual(raised.exception.code, 2)


if __name__ == "__main__":
    unittest.main()
