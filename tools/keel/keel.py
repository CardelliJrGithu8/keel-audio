#!/usr/bin/env python3
"""The keel command line (docs/TOOLING.md).

    keel new <Name> [--kind effect|instrument] [--editor]     scaffold a product under products/
    keel validate <model> [--name <bundle name>]              the Keel validator host and the format validators
    keel render <scenario.json> -o <out.wav> [...]            the offline host (keel-render)
    keel profile <model> [--seconds 2] [...]                  block-time report from a measured render
    keel trace <model> [--seconds 1] [...]                    realtime violations with symbolised frames (Guarded)
    keel params export <model> [--format text|json|md|schema] the parameter table or the preset state schema
    keel params list                                          the registered models
    keel bench [--filter <f>] [--compare] [--merge]           run the benchmark executables, compare, merge baselines
    keel package <name> [--app <exe>] [--version <v>]         zip the bundles and the standalone app with a manifest
    keel embed <name> <files...> --out <dir>                  generate a resource table from files
    keel docs [--out <dir>]                                   render the documentation site

Every command takes --build-dir <dir> (default: $KEEL_BUILD_DIR, else %LOCALAPPDATA%/keel-build/win-msvc)
and --config <Guarded|Release> where a built tool is involved.
"""
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

from keelcli.main import main  # noqa: E402

if __name__ == "__main__":
    raise SystemExit(main(sys.argv[1:]))
