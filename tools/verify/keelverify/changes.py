"""What git knows: which files differ from a base, what each file's content is, and what kind of file it is.

A fingerprint is a hash over (path, content id) pairs, so it is the same for the same inputs whichever commit,
branch or worktree they are in, and different the moment one input's bytes differ - committed or not.
"""
import fnmatch
import hashlib
import subprocess

# What a path is, first match wins. "doc" files are read by people and by the documentation checks, never by
# a compiler; "build" files decide what is built and how, so a change to one reaches everything.
KINDS = [
    ("build", ["CMakeLists.txt", "*/CMakeLists.txt", "*.cmake", "CMakePresets.json", "cmake/*", "third_party/*",
               "scripts/win-env.cmd", "*.cmake.in", "vcpkg.json"]),
    ("doc", ["*.md", "docs/*", "LICENSE", "LICENSE.*", "NOTICE*", ".github/*", ".gitignore", ".gitattributes",
             ".clang-format", ".clang-tidy", ".editorconfig"]),
    ("code", ["*.cpp", "*.hpp", "*.h", "*.c", "*.cc", "*.cxx", "*.hxx", "*.inl", "*.ipp", "*.mm", "*.m", "*.rc",
              "*.def", "*.natvis"]),
    ("script", ["*.py", "*.ps1", "*.cmd", "*.bat", "*.sh"]),
]

# What a change touches, by where it is. Every tag is a reason a cheaper level may not be enough (policy.py).
TAGS = [
    ("concurrency", ["keel/rt/*", "*executor*", "*worker_pool*", "*mailbox*", "*spsc*", "*task_set*", "*atomic*",
                     "*thread*"]),
    ("memory", ["keel/base/*memory*", "keel/base/*arena*", "keel/base/*pool*", "keel/base/src/guard/*",
                "*fixed_vector*", "*bounded_vector*"]),
    ("foundation", ["keel/base/*", "keel/testing/*", "keel/bench/*"]),
    ("plugin-interface", ["formats/*", "keel/processor/*host_link*", "keel/processor/*spec*"]),
    ("parameters", ["keel/params/*"]),
    ("state", ["keel/state/*", "keel/presets/*", "*serial*", "*migration*", "*codec*"]),
    ("platform", ["*/windows/*", "*/macos/*", "*/linux/*", "*/posix/*", "*win32*", "keel/ui/platform/*",
                  "keel/ui/gpu/*", "devices/*"]),
    ("dsp", ["keel/dsp/*", "keel/simd/*", "keel/spectral/*", "keel/grains/*", "keel/conv/*", "*/kernels/*"]),
    ("gui", ["keel/ui/*"]),
    ("verification", ["scripts/four_legs.ps1", "scripts/gates.ps1", "scripts/verify.py", "tools/verify/*",
                      "scripts/check_*.py"]),
]


def _matches(path, patterns):
    return any(fnmatch.fnmatchcase(path, pattern) for pattern in patterns)


def kind_of(path):
    for kind, patterns in KINDS:
        if _matches(path, patterns):
            return kind
    return "data"


def tags_of(path):
    return {tag for tag, patterns in TAGS if _matches(path, patterns)}


def git(repo, *args, stdin=None):
    result = subprocess.run(["git", "-C", repo, "-c", "core.quotepath=false"] + list(args), input=stdin,
                            capture_output=True, text=True, encoding="utf-8", errors="replace")
    if result.returncode != 0:
        raise RuntimeError("git %s: %s" % (" ".join(args[:3]), result.stderr.strip()[:300]))
    return result.stdout


def merge_base(repo, base):
    return git(repo, "merge-base", base, "HEAD").strip()


def changed_since(repo, base):
    """{path: status letter} for everything that differs between the merge base with `base` and the files
    on disk now: committed, staged, unstaged and untracked alike. A rename is its two paths."""
    changed = {}
    for line in git(repo, "diff", "--name-status", "--no-renames", merge_base(repo, base)).splitlines():
        status, _, path = line.partition("\t")
        if path:
            changed[path] = status[:1]
    for path in git(repo, "ls-files", "--others", "--exclude-standard").splitlines():
        if path:
            changed[path] = "A"
    return changed


def blob_ids(repo):
    """{path: content id} of every tracked or untracked-and-not-ignored file as it is on disk now."""
    ids = {}
    for line in git(repo, "ls-files", "-s").splitlines():
        meta, _, path = line.partition("\t")
        ids[path] = meta.split()[1]
    dirty = set(git(repo, "diff", "--name-only").splitlines())
    dirty |= set(git(repo, "ls-files", "--others", "--exclude-standard").splitlines())
    gone = set(git(repo, "ls-files", "--deleted").splitlines())
    for path in gone:
        ids.pop(path, None)
    present = sorted(path for path in dirty if path and path not in gone)
    if present:
        hashed = git(repo, "hash-object", "--stdin-paths", stdin="\n".join(present) + "\n").split()
        ids.update(zip(present, hashed))
    return ids


def fingerprint(paths, ids, *extra):
    """One hash for a set of inputs. A path with no content (deleted, generated) contributes its absence."""
    digest = hashlib.sha256()
    for item in extra:
        digest.update(("#" + str(item) + "\n").encode("utf-8"))
    for path in sorted(paths):
        digest.update((path + "\0" + ids.get(path, "-") + "\n").encode("utf-8"))
    return digest.hexdigest()[:24]


def code_fingerprint(ids):
    """Everything that is not a "doc": the inputs a whole-tree verdict covers."""
    return fingerprint([path for path in ids if kind_of(path) != "doc"], ids, "code")


class Change:
    """A set of changed paths, sorted into kinds and tagged."""

    def __init__(self, changed):
        self.paths = dict(changed)
        self.by_kind = {}
        self.tags = set()
        for path in self.paths:
            self.by_kind.setdefault(kind_of(path), []).append(path)
            if kind_of(path) != "doc":
                self.tags |= tags_of(path)

    def kinds(self):
        return set(self.by_kind)

    def only_docs(self):
        return self.kinds() <= {"doc"}

    def build_inputs(self):
        return sorted(path for path in self.paths if kind_of(path) != "doc")
