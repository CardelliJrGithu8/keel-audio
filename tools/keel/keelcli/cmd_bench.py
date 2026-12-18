"""keel bench: `keel bench [--filter <substring>] [--only <exe substring>] [--out <dir>] [--compare]
[--merge] [--baseline <file>] [--min-seconds <s>]` runs every *_bench executable of the build
(modules, examples, products - a product's is named by its own target) with --json, then compares
the run with the baseline (docs/adr/0016, scripts/bench_compare.py) and merges it into the baseline
file (entries replaced by name, new ones appended). The baseline defaults to the one file under
benchmarks/baselines/ that ends in -<compiler>-<config>.json for the compiler the run names, else
the one file ending in -<config>.json; a machine class with several such files needs --baseline.
Check the machine is quiet and the canary (keel_rt_bench --filter spsc, about 1.6 ns) before
merging (docs/BENCHMARKS.md, Baselines)."""
import json
import sys
import time
from pathlib import Path

from .common import REPO_ROOT, CliError, build_dir, config_of, find_benches, read_json, write_json
from .common import run as run_process


def configure(parser, add_common):
    add_common(parser, "Release")
    parser.add_argument("--filter", help="benchmark name filter passed to every executable")
    parser.add_argument("--only", help="run only executables whose file name contains this")
    parser.add_argument("--out", help="directory for the run's JSON files (default: <build>/bench-runs/<timestamp>)")
    parser.add_argument("--compare", action="store_true", help="compare the run with the baseline")
    parser.add_argument("--merge", action="store_true", help="merge the run into the baseline")
    parser.add_argument("--baseline", help="baseline JSON file")
    parser.add_argument("--min-seconds", type=float, help="minimum seconds per benchmark")
    parser.add_argument("--threshold", type=float, default=0.05, help="regression threshold for --compare (fraction)")


def default_baseline(config: str, compiler: str = "", directory=None) -> Path:
    """The baseline for this configuration: the one file `*-<compiler>-<config>.json` when the run names its
    compiler and exactly one such file exists (so a clang-cl baseline lives beside the MSVC one), else the one
    file ending in `-<config>.json`. Anything else needs --baseline."""
    directory = Path(directory) if directory else REPO_ROOT / "benchmarks" / "baselines"
    if compiler:
        named = sorted(directory.glob(f"*-{compiler.lower()}-{config.lower()}.json"))
        if len(named) == 1:
            return named[0]
    candidates = sorted(directory.glob(f"*-{config.lower()}.json"))
    if len(candidates) != 1:
        raise CliError(f"expected one baseline for {config}{' and ' + compiler if compiler else ''} under {directory}, "
                       f"found {len(candidates)}; pass --baseline")
    return candidates[0]


def compiler_of(run_paths) -> str:
    """The compiler the run files name (the bench harness writes it), from the first that names one."""
    for path in run_paths:
        compiler = read_json(path).get("compiler")
        if compiler:
            return str(compiler)
    return ""


def merge_into(baseline_path: Path, run_paths) -> tuple:
    baseline = read_json(baseline_path)
    results = baseline.setdefault("results", [])
    index = {r["name"]: i for i, r in enumerate(results)}
    added = replaced = 0
    for run_path in run_paths:
        run = read_json(run_path)
        for entry in run.get("results", []):
            name = entry["name"]
            if name in index:
                results[index[name]] = entry
                replaced += 1
            else:
                index[name] = len(results)
                results.append(entry)
                added += 1
        baseline["timestamp"] = max(int(baseline.get("timestamp", 0)), int(run.get("timestamp", 0)))
    write_json(baseline_path, baseline)
    return replaced, added, len(results)


def run(args):
    build = build_dir(args)
    config = config_of(args, "Release")
    benches = find_benches(build, config)
    if args.only:
        benches = [b for b in benches if args.only in b.name]
    if not benches:
        raise CliError(f"no benchmark executables under {build} for {config}; build the *_bench targets first")
    out_dir = Path(args.out) if args.out else build / "bench-runs" / time.strftime("%Y%m%d-%H%M%S")
    out_dir.mkdir(parents=True, exist_ok=True)
    run_paths = []
    for exe in benches:
        json_path = out_dir / (exe.stem + ".json")
        command = [exe, "--json", json_path]
        if args.filter:
            command += ["--filter", args.filter]
        if args.min_seconds:
            command += ["--min-seconds", str(args.min_seconds)]
        print(f"== {exe.name}")
        result = run_process(command, check=False)
        if result.returncode != 0:
            print(f"   failed with {result.returncode}", file=sys.stderr)
            continue
        if json_path.exists():
            run_paths.append(json_path)
    print(f"bench: {len(run_paths)} run file(s) under {out_dir}")
    if not (args.compare or args.merge):
        return 0
    baseline = Path(args.baseline) if args.baseline else default_baseline(config, compiler_of(run_paths))
    if args.compare:
        # One combined run file so the comparison covers every executable at once; it carries the
        # first run's header (keel_bench, timestamp, compiler, configuration, cpu), which the
        # comparison script checks before it reads a file.
        combined = {"results": []}
        for path in run_paths:
            run = read_json(path)
            for key in ("keel_bench", "timestamp", "compiler", "configuration", "cpu", "pinned_mask"):
                if key in run and key not in combined:
                    combined[key] = run[key]
            combined["results"].extend(run.get("results", []))
        combined_path = out_dir / "combined.json"
        write_json(combined_path, combined)
        result = run_process([sys.executable, REPO_ROOT / "scripts" / "bench_compare.py", baseline, combined_path,
                              "--threshold", str(args.threshold)], check=False)
        if result.returncode != 0:
            print("bench: the comparison reported regressions (see above)")
    if args.merge:
        replaced, added, total = merge_into(baseline, run_paths)
        print(f"bench: merged into {baseline.name}: {replaced} replaced, {added} added, {total} total")
    return 0
