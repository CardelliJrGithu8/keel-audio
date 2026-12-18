"""keel params: `keel params export <model> [--format text|json|md|schema] [--out <file>]` prints or
writes a model's parameter table (or, with --format schema, the JSON Schema of the instance state
a preset stores); `keel params list` names the registered models. Both run keel-render."""
import sys

from .common import CliError, render_tool
from .common import run as run_process

FORMAT_FLAGS = {"text": [], "json": ["--json"], "md": ["--md"], "schema": ["--schema"]}


def configure(parser, add_common):
    # The common options live on the actions, so they can follow the action's own arguments.
    sub = parser.add_subparsers(dest="action", metavar="<action>")
    export = sub.add_parser("export", help="print or write the parameter table or the state schema")
    export.add_argument("model", help="registered model name (keel params list)")
    export.add_argument("--format", choices=sorted(FORMAT_FLAGS), default="text")
    export.add_argument("--out", help="write to this file instead of stdout")
    add_common(export, "Release")
    listing = sub.add_parser("list", help="the registered models")
    add_common(listing, "Release")


def run(args):
    tool = render_tool(args)
    if args.action == "list":
        run_process([tool, "--list"], check=False)
        return 0
    if args.action != "export":
        raise CliError("keel params: expected 'export <model>' or 'list'")
    result = run_process([tool, "--params", args.model] + FORMAT_FLAGS[args.format], capture=True, check=False)
    if result.returncode != 0:
        sys.stderr.write(result.stderr)
        raise CliError(f"keel-render exited with {result.returncode}")
    if args.out:
        with open(args.out, "w", encoding="utf-8", newline="\n") as f:
            f.write(result.stdout)
        print(f"wrote {args.out}")
    else:
        sys.stdout.write(result.stdout)
    return 0
