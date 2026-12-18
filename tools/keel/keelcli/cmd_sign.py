"""keel sign: `keel sign <file or bundle>... (--pfx <file> | --thumbprint <sha1> | --dlib <dll> --dlib-metadata
<json>) [--timestamp-url <url>] [--description <text>]` Authenticode-signs Windows executables, DLLs and plug-in
binaries (a bundle's are found inside it) with SHA-256 through signtool, then has Windows verify each one.
`keel sign --verify <file>... [--thumbprint <sha1>]` only verifies. A certificate file's password comes from
$KEEL_SIGN_PFX_PASSWORD, never the command line (docs/INSTALLER.md §8)."""
from pathlib import Path

from . import signing
from .common import CliError


def configure(parser, add_common):
    parser.add_argument("files", nargs="+", help="files or bundles; a bundle's binaries are found inside it")
    parser.add_argument("--verify", action="store_true", help="only verify the signatures (with --thumbprint: and their signer)")
    parser.add_argument("--description", help="the signed program's name, which Windows shows when it asks for permission to run it")
    parser.add_argument("--url", help="a web page about the signed program (signtool /du)")
    signing.add_arguments(parser)


def run(args):
    paths = [Path(p) for p in args.files]
    missing = [str(p) for p in paths if not p.exists()]
    if missing:
        raise CliError("not found: " + ", ".join(missing))
    files = signing.portable_executables(paths)
    if not files:
        raise CliError("nothing among the files is code Windows loads: sign executables, DLLs and plug-in binaries")
    if args.verify:
        if args.pfx or args.dlib:
            raise CliError("--verify only checks signatures; --pfx and --dlib sign")
        verdicts = signing.verify(files, allow_untrusted_root=args.allow_untrusted_root, expected=signing.expected_thumbprint(args))
        for verdict in verdicts:
            print(signing.describe(verdict))
        return 0 if all(v["ok"] for v in verdicts) else 1
    if not signing.wants_signing(args):
        raise CliError("say which certificate signs: --pfx, --thumbprint or --dlib (or --verify to only verify)")
    signing.sign(args, files, description=args.description, url=args.url)
    return 0
