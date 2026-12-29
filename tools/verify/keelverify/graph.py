"""What the build system knows about a configured Ninja Multi-Config tree.

For every test ctest would run in a configuration: the program it runs and the closure - every source file
that program is compiled or linked from, headers included, as the compiler itself reported them (Ninja's deps
log). A file outside every closure cannot change what a test program does, which is what lets a change be
verified by the tests it can reach and no others.

A closure is exact for compiled inputs and blind to files a program opens at run time. Those are covered by
`Test.components`: the source directories a test's own sources live in, whose every tracked file counts as an
input of that test (changes.py).
"""
import json
import os
import re
import subprocess
from concurrent.futures import ThreadPoolExecutor

_OBJECT = re.compile(r"^(?P<subdir>.*?)(?:^|/)CMakeFiles/(?P<target>[^/]+)\.dir/(?P<rest>.+)\.(?:obj|o)$")


def _norm(path):
    return os.path.normcase(os.path.normpath(path))


class Tree:
    """One build directory: where it is, which source directory it was configured for, and its tools."""

    def __init__(self, directory):
        self.directory = os.path.abspath(directory)
        self.cache = {}
        cache_file = os.path.join(self.directory, "CMakeCache.txt")
        if os.path.exists(cache_file):
            with open(cache_file, "r", encoding="utf-8", errors="replace") as handle:
                for line in handle:
                    if "=" in line and not line.startswith(("#", "//")):
                        key, _, value = line.rstrip("\r\n").partition("=")
                        self.cache[key.partition(":")[0]] = value
        self.source = self.cache.get("CMAKE_HOME_DIRECTORY", "")
        self.ninja = self.cache.get("CMAKE_MAKE_PROGRAM", "ninja")
        self.ctest = self.cache.get("CMAKE_CTEST_COMMAND", "ctest")
        self.compiler = self.cache.get("CMAKE_CXX_COMPILER", "")
        self.unbuilt = set()     # configurations load() found with test programs that are not built yet

    def configured(self, config):
        return bool(self.cache) and os.path.exists(os.path.join(self.directory, "build-%s.ninja" % config))

    def relative(self, path):
        """A path as the build system wrote it -> relative to the source directory, with forward slashes,
        or None when it is not under the source directory (a system header, a generated file)."""
        if not os.path.isabs(path):
            path = os.path.join(self.directory, path)
        full = _norm(path)
        root = _norm(self.source)
        if not full.startswith(root + os.sep):
            return None
        return os.path.relpath(os.path.normpath(path), os.path.normpath(self.source)).replace("\\", "/")

    def run_ninja(self, config, *args):
        result = subprocess.run([self.ninja, "-C", self.directory, "-f", "build-%s.ninja" % config] + list(args),
                                capture_output=True, text=True, encoding="utf-8", errors="replace")
        return result.returncode, result.stdout


def parse_deps(text):
    """Ninja's `-t deps` output -> {object path with forward slashes: [dependency paths as written]}."""
    deps, current = {}, None
    for line in text.splitlines():
        if not line.strip():
            current = None
        elif not line[0].isspace():
            name = line.split(": #deps", 1)[0]
            current = deps.setdefault(name.replace("\\", "/"), [])
        elif current is not None:
            current.append(line.strip())
    return deps


def parse_inputs(text):
    """Ninja's `-t inputs` output -> the paths, unquoted."""
    return [line.strip().strip('"') for line in text.splitlines() if line.strip()]


def parse_query_inputs(text):
    """Ninja's `-t query` output for one output -> its direct inputs (the lines under "input:")."""
    inputs, inside = [], False
    for line in text.splitlines():
        stripped = line.strip()
        if stripped.startswith("input:"):
            inside = True
        elif stripped.startswith("outputs:"):
            inside = False
        elif inside and stripped:
            inputs.append(stripped.lstrip("|").strip().split(" ")[0].strip('"'))
    return inputs


def source_of_object(path):
    """`sub/dir/CMakeFiles/t.dir/Guarded/a/b.cpp.obj` -> ("t", "sub/dir/a/b.cpp"): CMake names an object after
    its source's path from the directory that defined the target, with `__` standing for `..`."""
    found = _OBJECT.match(path.replace("\\", "/"))
    if not found:
        return None, None
    rest = found.group("rest").split("/", 1)
    if len(rest) < 2:
        return found.group("target"), None
    relative = "/".join(".." if part == "__" else part for part in rest[1].split("/"))
    joined = os.path.normpath(os.path.join(found.group("subdir") or ".", relative)).replace("\\", "/")
    return found.group("target"), (None if joined.startswith("..") else joined)


def component_of(relative):
    """The unit a file belongs to for run-time data: two levels under keel/, products/, formats/, tools/,
    examples/, tests/; three under keel/ui/; otherwise its first directory ("" for a file at the root)."""
    parts = relative.split("/")
    if len(parts) < 2 or parts[0] in FLAT:
        return ""
    if parts[0] == "keel" and parts[1] == "ui" and len(parts) > 3:
        return "/".join(parts[:3])
    if parts[0] in ("keel", "products", "formats", "tools", "examples", "tests") and len(parts) > 2:
        return "/".join(parts[:2])
    return parts[0]


# Directories of independent scripts: a file there is nobody's run-time data, and a test is reached through
# the script it runs and the modules that script imports (python_imports), not through its neighbours.
FLAT = ("scripts", "bin")
_IMPORT = re.compile(r"^\s*(?:from\s+([A-Za-z_][\w.]*)\s+import|import\s+([A-Za-z_][\w.]*))", re.MULTILINE)


def python_imports(source_root, relative, seen=None):
    """The files of the source tree a Python script imports, directly or through what it imports: modules
    beside it and packages under its directory. The standard library and installed packages are not files
    of the tree and are left out."""
    seen = set() if seen is None else seen
    path = os.path.join(source_root, relative)
    try:
        with open(path, "r", encoding="utf-8", errors="replace") as handle:
            text = handle.read()
    except OSError:
        return seen
    directory = os.path.dirname(relative)
    for found in _IMPORT.finditer(text):
        module = (found.group(1) or found.group(2)).split(".")
        for depth in range(len(module), 0, -1):
            base = "/".join([directory] + module[:depth]) if directory else "/".join(module[:depth])
            for candidate in (base + ".py", base + "/__init__.py"):
                if candidate not in seen and os.path.isfile(os.path.join(source_root, candidate)):
                    seen.add(candidate)
                    python_imports(source_root, candidate, seen)
    return seen


class Test:
    def __init__(self, name, command):
        self.name = name
        self.command = command
        self.program = None      # the built program it runs, relative to the build directory, or None
        self.closure = set()     # source-relative files the program is compiled and linked from
        self.components = set()  # source directories its own sources (or its script) live in
        self.artifacts = set()   # other built files its command line names (a bundle, a tool)
        self.watch = set()       # source directories its command line names: any file under one is an input
        self.home = ""          # the component most of its own sources are in: whose test this is
        self.uses_build = False  # it finds built tools by itself (an environment variable names the tree)

    @property
    def compiled(self):
        return self.program is not None

    def outputs(self):
        return ([self.program] if self.program else []) + sorted(self.artifacts)


def attach(test, tree, direct_inputs, all_inputs, deps):
    """Fills one test's closure and components from what ninja said about one of its outputs."""
    for item in all_inputs:
        as_written = item.replace("\\", "/")
        for dependency in deps.get(as_written, []):
            relative = tree.relative(dependency)
            if relative:
                test.closure.add(relative)
        relative = tree.relative(item)
        if relative:
            test.closure.add(relative)
    counts = {}
    for item in direct_inputs:
        _, source = source_of_object(item)
        if source:
            component = component_of(source)
            test.components.add(component)
            counts[component] = counts.get(component, 0) + 1
    if counts and not test.home:
        # A test program also compiles the shared test main and the guard: its home is where most of it is.
        test.home = max(sorted(counts), key=lambda component: counts[component])


def _describe(tree, config, entry):
    """One ctest entry -> what its command line names: the program, other built files, scripts, directories."""
    command = entry.get("command") or []
    test = {"name": entry["name"], "command": command, "program": None, "artifacts": [], "files": [], "watch": [],
            "uses_build": False}
    build_root = _norm(tree.directory)
    for position, argument in enumerate(command):
        for piece in re.split(r"[;=]", argument):
            if not os.path.isabs(piece):
                continue
            if _norm(piece).startswith(build_root + os.sep):
                built = os.path.relpath(os.path.normpath(piece), tree.directory).replace("\\", "/")
                if position == 0:
                    test["program"] = built
                else:
                    test["artifacts"].append(built)
                continue
            relative = tree.relative(piece)
            if relative and os.path.isfile(os.path.join(tree.source, relative)):
                test["files"].append(relative)      # a script it runs, a file it is told to read
                if relative.endswith(".py"):
                    test["files"].extend(sorted(python_imports(tree.source, relative)))
            elif relative and os.path.isdir(os.path.join(tree.source, relative)):
                test["watch"].append(relative.rstrip("/") + "/")
    for prop in entry.get("properties", []):
        if prop.get("name") == "ENVIRONMENT" and build_root in _norm(" ".join(prop.get("value") or [])):
            test["uses_build"] = True
    return test


def resolved(entries):
    """Whether ctest named every test's program by its full path, which it does only for programs that exist."""
    return all(os.path.isabs(entry["command"][0]) for entry in entries if entry.get("command"))


def _stamp(tree, config):
    stamps = []
    for name in ("build-%s.ninja" % config, "CMakeCache.txt"):
        info = os.stat(os.path.join(tree.directory, name))
        stamps.append("%s:%d:%d" % (name, info.st_size, int(info.st_mtime)))
    return "|".join(stamps)


def _static(tree, config):
    """The part of the graph that only a reconfigure changes: each test's command line and, for every built
    file it names, ninja's transitive and direct inputs. Kept beside the tree until the build files change."""
    cache_path = os.path.join(tree.directory, ".keel-verify-%s.json" % config)
    stamp = _stamp(tree, config)
    if os.path.exists(cache_path):
        try:
            with open(cache_path, "r", encoding="utf-8") as handle:
                cached = json.load(handle)
            if cached.get("stamp") == stamp and cached.get("complete"):
                return cached
        except (OSError, ValueError):
            pass
    shown = subprocess.run([tree.ctest, "--test-dir", tree.directory, "-C", config, "--show-only=json-v1"],
                           capture_output=True, text=True, encoding="utf-8", errors="replace")
    if shown.returncode != 0:
        raise RuntimeError("ctest could not list the tests of %s: %s" % (tree.directory, shown.stderr.strip()[:300]))
    entries = json.loads(shown.stdout).get("tests", [])
    tests = [_describe(tree, config, entry) for entry in entries]
    # ctest names a program by its full path only once it exists. Before a configuration's first build it
    # gives the bare target name, no program can be matched to its inputs, and what is read then must not be
    # kept: the build files do not change when the programs appear, so the stamp would never notice.
    complete = resolved(entries)
    outputs = sorted({output for test in tests for output in ([test["program"]] if test["program"] else []) + test["artifacts"]})

    def ask(output):
        native = output.replace("/", os.sep)
        code, text = tree.run_ninja(config, "-t", "inputs", native)
        if code != 0:
            return output, None  # not something this tree builds (a file the test itself writes)
        _, query = tree.run_ninja(config, "-t", "query", native)
        return output, {"all": parse_inputs(text), "direct": parse_query_inputs(query)}

    with ThreadPoolExecutor(max_workers=8) as pool:
        inputs = {output: found for output, found in pool.map(ask, outputs) if found is not None}
    static = {"stamp": stamp, "tests": tests, "inputs": inputs, "complete": complete}
    if complete:
        try:
            with open(cache_path, "w", encoding="utf-8") as handle:
                json.dump(static, handle)
        except OSError:
            pass
    return static


def load(tree, config):
    """Every test of one configuration with its closure. Raises RuntimeError when the tree cannot say."""
    if not tree.configured(config):
        raise RuntimeError("%s is not configured for %s" % (tree.directory, config))
    static = _static(tree, config)
    if static["complete"]:
        tree.unbuilt.discard(config)
    else:
        tree.unbuilt.add(config)   # some test's program does not exist yet: nothing here can be scoped
    code, text = tree.run_ninja(config, "-t", "deps")
    if code != 0:
        raise RuntimeError("ninja could not report the dependencies of %s" % tree.directory)
    deps = parse_deps(text)
    tests = []
    for described in static["tests"]:
        test = Test(described["name"], described["command"])
        test.program = described["program"]
        # Only what this tree builds: a file a test is merely told about (a compile database, a folder it
        # writes into) is neither something to build nor something with inputs.
        test.artifacts = {artifact for artifact in described["artifacts"] if artifact in static["inputs"]}
        if test.program and test.program not in static["inputs"]:
            test.program = None
        test.watch = set(described["watch"])
        test.uses_build = described["uses_build"]
        for relative in described["files"]:
            test.closure.add(relative)
            test.components.add(component_of(relative))
        for directory in test.watch:
            test.components.add(component_of(directory + "x"))
            test.home = test.home or component_of(directory + "x")
        for output in test.outputs():
            found = static["inputs"].get(output)
            if found:
                attach(test, tree, found["direct"], found["all"], deps)
        tests.append(test)
    return tests


def reaches(test, path):
    """Whether a changed file (source-relative, forward slashes) is an input of this test."""
    if path in test.closure or any(path.startswith(directory) for directory in test.watch):
        return True
    component = component_of(path)
    return bool(component) and component in test.components
