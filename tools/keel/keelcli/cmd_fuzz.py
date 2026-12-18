"""keel fuzz: `keel fuzz [--target <substring>] [--seconds <s>] [--out <dir>] [--build-dir <tree>]` runs
the libFuzzer targets of a KEEL_BUILD_FUZZERS build (tests/fuzz, the win-clangcl-fuzz preset) for a
bounded time each over their corpora, keeps every crash, timeout or leak artifact under <out>, and fails
when any target found one (docs/TESTING.md). The seeds in tests/fuzz/corpus/<name> stay as they are; the
inputs the engine discovers accumulate in <build>/fuzz-corpus/<name> between runs. The AddressSanitizer
runtime directory of the LLVM install goes on PATH for the run."""
import os
import subprocess
import sys
import time
from pathlib import Path

from .common import REPO_ROOT, CliError, config_of


def configure(parser, add_common):
    add_common(parser, "Guarded")
    parser.add_argument("--target", help="run only fuzzers whose name contains this")
    parser.add_argument("--seconds", type=int, default=60, help="seconds per target (default 60)")
    parser.add_argument("--out", help="directory for artifacts and logs (default: <build>/fuzz-runs/<timestamp>)")
    parser.add_argument("--timeout", type=int, default=10, help="seconds one input may take before it counts as a hang")
    parser.add_argument("--rss-limit-mb", type=int, default=2048, help="memory limit per fuzzer process")


def fuzz_build_dir(args) -> Path:
    explicit = getattr(args, "build_dir", None) or os.environ.get("KEEL_BUILD_DIR")
    if explicit:
        return Path(explicit)
    local = os.environ.get("LOCALAPPDATA")
    if local:
        return Path(local) / "keel-build" / "win-clangcl-fuzz"
    return REPO_ROOT / "build" / "win-clangcl-fuzz"


def find_fuzzers(build: Path, config: str) -> list:
    exe = ".exe" if os.name == "nt" else ""
    found = []
    for base in (build / "tests" / "fuzz" / config, build / "tests" / "fuzz", build / "tests" / config):
        if base.exists():
            found += sorted(base.glob(f"keel_fuzz_*{exe}"))
    seen = set()
    unique = []
    for path in found:
        if path.name not in seen:
            seen.add(path.name)
            unique.append(path)
    return unique


def asan_runtime_dir():
    """The directory holding clang_rt.asan_dynamic-x86_64.dll (needed on PATH by ASan builds)."""
    roots = [Path(p) for p in (os.environ.get("ProgramFiles", r"C:\Program Files"), os.environ.get("ProgramW6432", "")) if p]
    for root in roots:
        for candidate in sorted((root / "LLVM" / "lib" / "clang").glob("*/lib/windows/clang_rt.asan_dynamic-x86_64.dll")):
            return candidate.parent
    return None


def run(args):
    build = fuzz_build_dir(args)
    config = config_of(args, "Guarded")
    fuzzers = find_fuzzers(build, config)
    if args.target:
        fuzzers = [f for f in fuzzers if args.target in f.name]
    if not fuzzers:
        raise CliError(f"no keel_fuzz_* executables under {build} for {config}; configure the win-clangcl-fuzz preset "
                       "and build (KEEL_BUILD_FUZZERS needs Clang)")
    out = Path(args.out) if args.out else build / "fuzz-runs" / time.strftime("%Y%m%d-%H%M%S")
    out.mkdir(parents=True, exist_ok=True)
    env = dict(os.environ)
    runtime = asan_runtime_dir()
    if runtime is not None:
        env["PATH"] = str(runtime) + os.pathsep + env.get("PATH", "")
    failures = 0
    for exe in fuzzers:
        name = exe.stem.removeprefix("keel_fuzz_")
        seeds = REPO_ROOT / "tests" / "fuzz" / "corpus" / name
        seeds.mkdir(parents=True, exist_ok=True)
        working = build / "fuzz-corpus" / name # the first directory is where libFuzzer writes what it finds
        working.mkdir(parents=True, exist_ok=True)
        log = out / f"{name}.log"
        command = [str(exe), str(working), str(seeds), f"-max_total_time={args.seconds}", f"-timeout={args.timeout}",
                   f"-rss_limit_mb={args.rss_limit_mb}", f"-artifact_prefix={out / name}-", "-print_final_stats=1"]
        print(f"== {exe.name}: {args.seconds} s over {seeds.relative_to(REPO_ROOT)} (+ {working})")
        with open(log, "w", encoding="utf-8") as sink:
            result = subprocess.run(command, stdout=sink, stderr=subprocess.STDOUT, env=env, check=False)
        tail = log.read_text(encoding="utf-8", errors="replace").splitlines()
        stats = [line for line in tail if line.startswith("stat::") and ("number_of_executed_units" in line or "peak_rss_mb" in line)]
        for line in stats:
            print("   " + line.replace("stat::", ""))
        if result.returncode != 0:
            failures += 1
            artifacts = sorted(out.glob(f"{name}-*"))
            print(f"   FAILED (exit {result.returncode}); artifacts: {[a.name for a in artifacts]}; log: {log}")
            for line in tail[-12:]:
                print("   | " + line)
        else:
            print(f"   ok; log: {log}")
    print(f"fuzz: {len(fuzzers)} target(s), {failures} with findings, artifacts under {out}")
    return 1 if failures else 0
