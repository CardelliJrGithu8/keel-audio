"""keel trace: `keel trace <model> [--limit 64] [--seconds 1] [--scenario <file>]` renders a generated
(or given) scenario through the Guarded keel-render with --trace and prints every realtime
violation (allocation, lock, blocking call, ...) with its symbolised call stack, deduplicated by
stack. Exit code 5 when violations were reported, so it can gate a check-in."""
from .common import CliError, build_dir, config_of, read_json, render_tool
from .common import run as run_process
from . import scenarios


def configure(parser, add_common):
    add_common(parser, "Guarded")
    parser.add_argument("model", help="registered model name (keel params list)")
    scenarios.add_scenario_options(parser)
    parser.set_defaults(seconds=1.0)
    parser.add_argument("--limit", type=int, default=64, help="reports to keep with frames (default 64)")


def run(args):
    config = config_of(args, "Guarded")
    tool = render_tool(args, "Guarded")
    info = scenarios.describe_model(args, args.model, "Guarded")
    out_dir = build_dir(args) / "trace" / scenarios.model_slug(args.model)
    scenario = scenarios.generate(args, args.model, info, out_dir)
    stats_path = out_dir / "stats.json"
    result = run_process([tool, "--scenario", scenario, "--out", out_dir / "render.wav", "--trace", str(args.limit),
                          "--stats-json", stats_path], check=False)
    if result.returncode != 0:
        raise CliError(f"keel-render exited with {result.returncode}")
    stats = read_json(stats_path)
    if not stats.get("guardCompiledIn"):
        raise CliError(f"the realtime guard is not compiled into the {config} tools; use --config Guarded")
    violations = int(stats.get("rtViolations", 0))
    print(f"trace: {args.model} {config}: {violations} violation(s), {stats.get('allocations', 0)} allocation(s) "
          f"over {stats['blocks']['count']} blocks; files under {out_dir}")
    return 5 if violations else 0
