"""keel validate: `keel validate <model> [--name <bundle name>] [--no-clap] [--no-vst3]` runs the Keel
validator host (keel-render --validate: host simulations, a guarded render, the partition check)
and, for the product's bundles under <build>/plugins/<config>/, clap-validator and the VST3 SDK
validator through scripts/validate_clap.py and scripts/validate_vst3.py. The bundle name
defaults to the model's display name (the bundles the build produces carry it)."""
import json
import sys
import argparse

from .common import REPO_ROOT, CliError, build_dir, bundle_paths, config_of, render_tool
from .common import run as run_process


def positive_count(value):
    number = int(value)
    if not 1 <= number <= 10000:
        raise argparse.ArgumentTypeError("must be between 1 and 10000")
    return number


def configure(parser, add_common):
    add_common(parser, "Guarded")
    parser.add_argument("model", help="registered model name (keel params list)")
    parser.add_argument("--name", help="bundle name (default: the model's display name)")
    parser.add_argument("--no-clap", action="store_true", help="skip clap-validator")
    parser.add_argument("--no-vst3", action="store_true", help="skip the VST3 validator")
    parser.add_argument("--no-render", action="store_true", help="skip the Keel validator host")
    parser.add_argument("--cycles", type=positive_count, default=3, help="simulated lifecycle cycles (1..10000, default 3)")
    parser.add_argument("--report", help="write a versioned evidence record and logs to a NEW directory")
    parser.add_argument("--timeout", type=positive_count, default=120, help="per-step timeout in seconds for --report")


def display_name(args) -> str:
    tool = render_tool(args, "Guarded")
    result = run_process([tool, "--params", args.model, "--json"], capture=True, check=False)
    if result.returncode != 0:
        sys.stderr.write(result.stderr)
        raise CliError(f"unknown model {args.model}")
    return json.loads(result.stdout)["name"]


def run(args):
    if args.report:
        from .validation_report import collect
        return collect(args)
    failures = 0
    if not args.no_render:
        tool = render_tool(args, "Guarded")
        print(f"== keel-render --validate {args.model}")
        result = run_process([tool, "--validate", args.model, "--cycles", args.cycles], check=False)
        failures += 1 if result.returncode != 0 else 0
    name = args.name or display_name(args)
    bundles = bundle_paths(build_dir(args), config_of(args, "Guarded"), name)
    for kind, script, skip in (("clap", "validate_clap.py", args.no_clap), ("vst3", "validate_vst3.py", args.no_vst3)):
        if skip:
            continue
        path = bundles[kind]
        if not path.exists():
            print(f"== {kind}: no bundle at {path} (build the plugin targets first)")
            failures += 1
            continue
        print(f"== {script} {path}")
        result = run_process([sys.executable, REPO_ROOT / "scripts" / script, path], check=False)
        failures += 1 if result.returncode != 0 else 0
    print(f"validate: {'PASS' if failures == 0 else 'FAIL'} ({failures} failing step(s))")
    return 0 if failures == 0 else 4
