"""Argument parsing and dispatch for the keel command line."""
import argparse
import importlib
import sys

from . import __version__
from .common import CliError

COMMANDS = {
    "new": ("cmd_new", "scaffold a product under products/"),
    "validate": ("cmd_validate", "run the Keel validator host and the format validators on a product"),
    "render": ("cmd_render", "render a scenario through the offline host (keel-render)"),
    "profile": ("cmd_profile", "block-time report of a model from a measured render"),
    "trace": ("cmd_trace", "realtime violations of a model with symbolised frames (Guarded build)"),
    "params": ("cmd_params", "parameter tables, preset state schemas, the model list"),
    "bench": ("cmd_bench", "run the benchmark executables; compare with and merge into the baselines"),
    "fuzz": ("cmd_fuzz", "run the libFuzzer targets of a fuzz build over their seed corpora"),
    "package": ("cmd_package", "zip a product's bundles and standalone app with a manifest; build its Windows Setup program"),
    "sign": ("cmd_sign", "Authenticode-sign Windows binaries with signtool and verify them"),
    "embed": ("cmd_embed", "generate a resource table (byte arrays and a lookup) from files"),
    "docs": ("cmd_docs", "render the documentation site"),
}


def add_common(parser: argparse.ArgumentParser, config_default: str = "Release") -> None:
    parser.add_argument("--build-dir", help="build tree (default: $KEEL_BUILD_DIR or %%LOCALAPPDATA%%/keel-build/win-msvc)")
    # No parser default: common.config_of() falls back to $KEEL_CONFIG, then the command's own default.
    parser.add_argument("--config", default=None,
                        help=f"configuration of the built tools (default: $KEEL_CONFIG or {config_default})")


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(prog="keel", description="The Keel command line (docs/TOOLING.md).")
    parser.add_argument("--version", action="version", version=f"keel {__version__}")
    subparsers = parser.add_subparsers(dest="command", metavar="<command>")
    for name, (module_name, help_text) in COMMANDS.items():
        module = importlib.import_module(f"keelcli.{module_name}")
        sub = subparsers.add_parser(name, help=help_text, description=module.__doc__)
        module.configure(sub, add_common)
        sub.set_defaults(run=module.run)
    return parser


def main(argv) -> int:
    if hasattr(sys.stdout, "reconfigure"):
        # Line buffering keeps our headings in order with the tools' output. backslashreplace: a
        # path the console's code page cannot spell (a build tree under a Cyrillic account name on
        # a cp1252 system) is printed escaped, instead of failing a command whose work was done.
        sys.stdout.reconfigure(line_buffering=True, errors="backslashreplace")
    parser = build_parser()
    args = parser.parse_args(argv)
    if not getattr(args, "command", None):
        parser.print_help()
        return 1
    try:
        return int(args.run(args) or 0)
    except CliError as error:
        print(f"keel {args.command}: {error}", file=sys.stderr)
        return 1
    except KeyboardInterrupt:
        return 130
