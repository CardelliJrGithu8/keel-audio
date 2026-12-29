"""keel profile: `keel profile <model> [--seconds 2] [--block 512] [--random-blocks] [--kind ...]
[--scenario <file>] [--json <file>]` renders a generated (or given) scenario through keel-render
with --measure and prints the block-time report: mean, percentiles and the worst block against
the block budget, realtime counters, signal statistics. Outputs land under
<build>/profile/<model>/ (scenario, input, render, stats.json). A Release build measures the
product; a Guarded build additionally reports realtime violations and allocations."""
import math
import shutil
from pathlib import Path

from .common import CliError, build_dir, config_of, read_json, render_tool
from .common import run as run_process
from . import scenarios


def configure(parser, add_common):
    add_common(parser, "Release")
    parser.add_argument("model", help="registered model name (keel params list)")
    scenarios.add_scenario_options(parser)
    parser.add_argument("--json", help="also copy the statistics JSON to this file")


def db(value: float) -> str:
    return "-inf" if value <= 0.0 else f"{20.0 * math.log10(value):.1f} dBFS"


# The fewest blocks whose times are 95 % likely to include one above the true 99th percentile:
# the smallest n with 0.99^n <= 0.05, ceil(ln 0.05 / ln 0.99) = 299. The same number as
# render::kP99TailBlocks (keel/render/renderer.hpp), which keel-render's own text report uses; the
# JSON this reads carries the block count, not the verdict, so the line is repeated here.
P99_TAIL_BLOCKS = 299


def report(stats: dict) -> str:
    b = stats["blocks"]
    largest = max(1, int(b["largest"]))
    budget_micros = largest / float(stats["sampleRate"]) * 1e6
    worst_pct = b["worstMicros"] / budget_micros * 100.0
    mean_pct = b["meanMicros"] / budget_micros * 100.0
    count = int(b["count"])
    underpowered = count < P99_TAIL_BLOCKS
    lines = [
        f"profile: {stats['model']}  {stats['sampleRate']:g} Hz, {stats['maxFrames']} max frames, {stats['blockPlan']}, "
        f"{b['count']} blocks ({b['smallest']}..{b['largest']} frames)",
        f"  block time   mean {b['meanMicros'] / 1000:.3f} ms   p50 {b['p50Micros'] / 1000:.3f}   p90 {b['p90Micros'] / 1000:.3f}   "
        f"p99 {b['p99Micros'] / 1000:.3f}{'*' if underpowered else ''}   worst {b['worstMicros'] / 1000:.3f} ms (block {b['worstIndex']})",
        f"  budget       {largest} frames = {budget_micros / 1000:.3f} ms; worst block {worst_pct:.1f} %, mean {mean_pct:.1f} %",
        f"  realtime     {stats['rtViolations']} violations, {stats['allocations']} allocations"
        f"{'' if stats.get('guardCompiledIn') else ' (guard not compiled in: use --config Guarded to check)'}",
        f"  signal       peak {db(stats['peak'])}, rms {db(stats['rms'])}, dc {stats['dc']:.6f}, non-finite {stats['nonFiniteSamples']}",
        f"  latency {stats['latency']} frames, tail {stats['tail']} frames, dropped automation {stats['droppedAutomation']}, "
        f"dropped events {stats['droppedEvents']}",
    ]
    if underpowered:
        # Worded for the failing side: 299 blocks would not certify the value either. keel-render's
        # percentile is index ceil(0.99 n) - 1, the last one for every n up to 99.
        lines.insert(2, f"  * p99 from {count} blocks, fewer than {P99_TAIL_BLOCKS}: too few to be 95 % likely to contain a block "
                        f"above the true 99th percentile{'; below 100 blocks it is the worst block' if count < 100 else ''}")
    return "\n".join(lines)


def run(args):
    config = config_of(args, "Release")
    tool = render_tool(args, "Release")
    info = scenarios.describe_model(args, args.model, "Release")
    out_dir = build_dir(args) / "profile" / scenarios.model_slug(args.model)
    scenario = scenarios.generate(args, args.model, info, out_dir)
    stats_path = out_dir / "stats.json"
    result = run_process([tool, "--scenario", scenario, "--out", out_dir / "render.wav", "--measure", "--stats-json", stats_path],
                         capture=True, check=False)
    if result.returncode != 0:
        raise CliError(f"keel-render exited with {result.returncode}\n{result.stderr or result.stdout}")
    stats = read_json(stats_path)
    print(report(stats))
    print(f"  configuration {config}; files under {out_dir}")
    if args.json:
        shutil.copyfile(stats_path, args.json)
        print(f"  wrote {args.json}")
    return 0
