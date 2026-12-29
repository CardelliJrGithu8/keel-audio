"""One leg at a time: build what a plan names, run the tests it names, and read ctest's own verdicts.

A leg is one build directory in one configuration. Its identity is the compiler, the configuration and the
options the tree was configured with, so a result measured on one leg is never taken for another's.
"""
import glob
import hashlib
import os
import re
import subprocess
import time
import xml.etree.ElementTree as ElementTree

from . import graph

MANY_OUTPUTS = 40      # above this, naming outputs costs more than letting ninja find the work in `all`
COMMAND_ROOM = 6000    # cmd.exe takes 8191 characters; a longer test list is run in pieces


class Leg:
    def __init__(self, directory, config, label=None):
        self.tree = graph.Tree(directory)
        self.config = config
        self.label = label or "%s %s" % (os.path.basename(self.tree.directory), config)

    def identity(self):
        digest = hashlib.sha256()
        digest.update(os.path.basename(self.tree.compiler).lower().encode())
        for path in sorted(glob.glob(os.path.join(self.tree.directory, "CMakeFiles", "*", "CMakeCXXCompiler.cmake"))):
            with open(path, "rb") as handle:
                digest.update(handle.read())
        for key in sorted(self.tree.cache):
            if key.startswith(("KEEL_", "CMAKE_CXX_FLAGS", "CMAKE_C_FLAGS", "CMAKE_EXE_LINKER_FLAGS", "CMAKE_MSVC_")):
                digest.update(("%s=%s\n" % (key, self.tree.cache[key])).encode())
        return "%s:%s:%s" % (os.path.basename(self.tree.compiler).lower(), self.config, digest.hexdigest()[:12])

    def usable(self):
        return self.tree.configured(self.config) and " " not in self.tree.directory


def _shell(source, wrapper, command, log):
    """Runs one command line from the source directory, through the project's environment script when it
    has one, appending everything it prints to `log`. Returns (exit code, seconds)."""
    line = (wrapper + " " + command) if wrapper else command
    started = time.time()
    with open(log, "a", encoding="utf-8", errors="replace") as handle:
        handle.write("\n$ %s\n" % line)
        handle.flush()
        done = subprocess.run(line, shell=True, cwd=source, stdout=handle, stderr=subprocess.STDOUT)
    return done.returncode, time.time() - started


def target_names(outputs):
    """The outputs as ninja's command line names them, or "" for everything: when `outputs` is None or long,
    or when one of them cannot be named. An output whose path has a space or a character outside ASCII
    ("Keel Metadata Ω.vst3") cannot: the line goes through cmd and the environment script, which split it
    at the space and read it in the console's code page (2026-12-07: ninja refused "plugins/Guarded/Keel"
    and the leg's build failed before it began)."""
    if outputs is None or len(outputs) > MANY_OUTPUTS or any(" " in o or not o.isascii() for o in outputs):
        return ""
    return " ".join(o.replace("/", "\\") for o in sorted(outputs))


def build(leg, outputs, jobs, wrapper, log):
    """Builds the named outputs (paths relative to the build directory), or everything when `outputs` is
    None or long. Returns (exit code, seconds, steps ninja ran)."""
    names = target_names(outputs)
    before = os.path.getsize(log) if os.path.exists(log) else 0
    code, seconds = _shell(leg.tree.source, wrapper,
                           "ninja -C %s -f build-%s.ninja -j %d %s" % (leg.tree.directory, leg.config, jobs, names), log)
    steps = 0
    with open(log, "r", encoding="utf-8", errors="replace") as handle:
        handle.seek(before)
        for line in handle:
            found = re.match(r"^\[(\d+)/(\d+)\] ", line)
            if found:
                steps = max(steps, int(found.group(2)))
            elif "no work to do" in line:
                steps = 0   # nothing was compiled or linked: what the compiler said before still stands
    return code, seconds, steps


def _pieces(names):
    piece, room = [], COMMAND_ROOM
    for name in names:
        if piece and room < len(name) + 1:
            yield piece
            piece, room = [], COMMAND_ROOM
        piece.append(name)
        room -= len(name) + 1
    if piece:
        yield piece


def read_junit(path):
    """ctest's JUnit file -> {test name: (passed, seconds)}. A test ctest did not run is not in the result; one
    that ran and skipped itself is there with None for passed."""
    results = {}
    try:
        root = ElementTree.parse(path).getroot()
    except (OSError, ElementTree.ParseError):
        return results
    for case in root.iter("testcase"):
        status = (case.get("status") or "").lower()
        if case.find("skipped") is not None and status != "disabled":
            # The test ran and said it does not apply here (its skip return code): neither a pass nor a gap.
            results[case.get("name")] = (None, 0.0)
            continue
        if status in ("notrun", "disabled"):
            continue
        failed = status == "fail" or case.find("failure") is not None or case.find("error") is not None
        try:
            seconds = float(case.get("time") or 0.0)
        except ValueError:
            seconds = 0.0
        results[case.get("name")] = (not failed, seconds)
    return results


def run_tests(leg, names, jobs, wrapper, log, scratch):
    """Runs the named tests (every test when `names` is None). Returns ({name: (passed, seconds)}, seconds).
    A name that ctest reports nothing for is absent from the result: the caller must not call it passed."""
    results, total = {}, 0.0
    groups = [None] if names is None else list(_pieces(sorted(names)))
    for index, group in enumerate(groups):
        junit = os.path.join(scratch, "junit-%s-%s-%d-%d.xml" % (os.path.basename(leg.tree.directory), leg.config, os.getpid(), index))
        if os.path.exists(junit):
            os.remove(junit)
        select = "" if group is None else ' -R "^(%s)$"' % "|".join(re.escape(name) for name in group)
        _, seconds = _shell(leg.tree.source, wrapper,
                            "ctest --test-dir %s -C %s%s -j %d --output-on-failure --no-tests=error --output-junit %s"
                            % (leg.tree.directory, leg.config, select, jobs, junit), log)
        total += seconds
        results.update(read_junit(junit))
    return results, total


def inputs_of(test, ids):
    """Every file whose content a test's result depends on: what it is compiled from, every tracked file of
    the components its own sources are in, and everything under a directory its command line names."""
    from . import changes
    files = set(test.closure)
    for path in ids:
        if changes.kind_of(path) == "doc":
            continue
        component = graph.component_of(path)
        if (component and component in test.components) or any(path.startswith(d) for d in test.watch):
            files.add(path)
    return files
