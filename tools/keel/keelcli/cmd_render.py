"""keel render: the offline host. `keel render <scenario.json> -o <out.wav> [-- keel-render options]`;
options after `--` pass through to keel-render (--measure, --in-place, --load-state, --save-state,
--start, --zero-length-every, --stats-json, --trace)."""
from .common import CliError, render_tool
from .common import run as run_process


def configure(parser, add_common):
    add_common(parser, "Release")
    parser.add_argument("scenario", help="scenario file (JSON)")
    parser.add_argument("-o", "--out", required=True, help="output WAV (32-bit float)")
    parser.add_argument("passthrough", nargs="*", help="further keel-render options (after --)")


def run(args):
    tool = render_tool(args)
    command = [tool, "--scenario", args.scenario, "--out", args.out] + list(args.passthrough)
    result = run_process(command, check=False)
    if result.returncode != 0:
        raise CliError(f"keel-render exited with {result.returncode}")
    return 0
