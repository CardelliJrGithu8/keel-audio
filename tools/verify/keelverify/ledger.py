"""The evidence: what was verified, on which inputs, with what result and at what cost - and what is owed.

Kept in the repository's common git directory (`<git dir>/keel-verify/`), so every worktree of one repository
on one machine reads and writes the same record, and none of it is ever committed.

    evidence.jsonl   one line per test result: the leg, the test, the fingerprint of its inputs, the result
    runs.jsonl       one line per run: level, scope, verdict, the fingerprint of the code, counts and times
    debt.json        per branch, what a cheaper level left for a later one
    machine.json     what is true of this machine (processors to stay off)
    worktrees.json   per worktree, where its build trees are

A result is evidence for exactly the inputs it was measured on. A passing line is reused only when the same
test, on the same leg, has the same fingerprint - so an input that changed invalidates it by construction,
with nothing to remember.
"""
import json
import os
import time

from . import changes

# The five things a report may say of a check, and nothing else (docs/VERIFICATION.md).
PASSED, FAILED, NOT_RUN, DEFERRED, INVALIDATED = "passed", "failed", "not run", "deferred", "invalidated"
# How a "passed" was arrived at when not by running it just now.
REUSED, UNAFFECTED = "reused", "unaffected"


class Ledger:
    def __init__(self, repo, directory=None):
        self.repo = repo
        if directory is None:
            common = changes.git(repo, "rev-parse", "--git-common-dir").strip()
            if not os.path.isabs(common):
                common = os.path.join(repo, common)
            directory = os.path.join(common, "keel-verify")
        self.directory = directory
        os.makedirs(self.directory, exist_ok=True)
        self._evidence = None

    def _path(self, name):
        return os.path.join(self.directory, name)

    def _append(self, name, record):
        with open(self._path(name), "a", encoding="utf-8") as handle:
            handle.write(json.dumps(record, sort_keys=True) + "\n")

    def _lines(self, name):
        try:
            with open(self._path(name), "r", encoding="utf-8") as handle:
                for line in handle:
                    line = line.strip()
                    if line:
                        try:
                            yield json.loads(line)
                        except ValueError:
                            continue  # a line cut short by a killed writer: the others stand
        except OSError:
            return

    def _json(self, name, default):
        try:
            with open(self._path(name), "r", encoding="utf-8") as handle:
                return json.load(handle)
        except (OSError, ValueError):
            return default

    def _write_json(self, name, value):
        temporary = self._path(name + ".tmp-%d" % os.getpid())
        with open(temporary, "w", encoding="utf-8") as handle:
            json.dump(value, handle, indent=1, sort_keys=True)
        os.replace(temporary, self._path(name))

    # ---- test results ------------------------------------------------------------------------------------

    def record_test(self, leg, test, fingerprint, status, seconds, run, note=""):
        record = {"leg": leg, "test": test, "fingerprint": fingerprint, "status": status,
                  "seconds": round(seconds, 2), "run": run, "at": time.strftime("%Y-%m-%d %H:%M:%S")}
        if note:
            record["note"] = note
        self._append("evidence.jsonl", record)
        if self._evidence is not None:
            self._evidence[(leg, test, fingerprint)] = record

    def passed_before(self, leg, test, fingerprint):
        """The last result recorded for exactly these inputs, if it is a pass; otherwise None. A later
        failure on the same inputs takes a pass back: the newest line is the one that counts."""
        if self._evidence is None:
            self._evidence = {}
            for record in self._lines("evidence.jsonl"):
                self._evidence[(record.get("leg"), record.get("test"), record.get("fingerprint"))] = record
        found = self._evidence.get((leg, test, fingerprint))
        return found if found and found.get("status") == PASSED else None

    def seconds_of(self, test):
        """The median time a test has taken when it ran, over every leg, or None: the governor's history."""
        times = sorted(r["seconds"] for r in self._lines("evidence.jsonl")
                       if r.get("test") == test and r.get("status") in (PASSED, FAILED))
        return times[len(times) // 2] if times else None

    # ---- runs --------------------------------------------------------------------------------------------

    def record_run(self, record):
        record = dict(record)
        record.setdefault("at", time.strftime("%Y-%m-%d %H:%M:%S"))
        self._append("runs.jsonl", record)

    def runs(self):
        return list(self._lines("runs.jsonl"))

    def verdict_for(self, code_fingerprint, level, scope="affected", base=None):
        """A passing run that covers these inputs at this level or above, or None. A run of scope "affected"
        covers a landing only against the base it was planned from; a run of scope "all" covers any."""
        for record in reversed(self.runs()):
            if record.get("code") != code_fingerprint or record.get("verdict") != PASSED:
                continue
            if record.get("level", 0) < level:
                continue
            if scope == "all" and record.get("scope") != "all":
                continue
            if record.get("scope") == "affected" and base is not None and record.get("base") != base:
                continue
            return record
        return None

    # ---- what is owed ------------------------------------------------------------------------------------

    def owe(self, branch, level, scope, why, commit):
        debt = self._json("debt.json", {})
        entries = [e for e in debt.get(branch, []) if (e["level"], e["scope"]) != (level, scope)]
        entries.append({"level": level, "scope": scope, "why": why, "since": commit, "at": time.strftime("%Y-%m-%d %H:%M:%S")})
        debt[branch] = entries
        self._write_json("debt.json", debt)

    def settle(self, branch, level, scope):
        """A run at `level` settles what was owed at that level or below; a run of every test settles both scopes."""
        debt = self._json("debt.json", {})
        kept = [e for e in debt.get(branch, []) if e["level"] > level or (e["scope"] == "all" and scope != "all")]
        if kept:
            debt[branch] = kept
        else:
            debt.pop(branch, None)
        self._write_json("debt.json", debt)

    def owed(self, branch=None):
        debt = self._json("debt.json", {})
        return debt if branch is None else debt.get(branch, [])

    # ---- the machine and the worktree --------------------------------------------------------------------

    def machine(self):
        return self._json("machine.json", {})

    def set_machine(self, key, value):
        machine = self.machine()
        machine[key] = value
        self._write_json("machine.json", machine)

    def root_of(self, worktree):
        return self._json("worktrees.json", {}).get(os.path.normcase(os.path.abspath(worktree)))

    def set_root(self, worktree, root):
        roots = self._json("worktrees.json", {})
        roots[os.path.normcase(os.path.abspath(worktree))] = root
        self._write_json("worktrees.json", roots)
