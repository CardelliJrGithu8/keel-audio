"""keel new: `keel new <Name> [--kind effect|instrument] [--editor] [--external] [--vendor <v>]
[--id <reverse-dns>] [--dir <dir>] [--force]` scaffolds a product from the templates in
tools/keel/templates: a processor::Model with a parameter table, its registry hook, a conformance
test, a benchmark, the CMake targets (module, tests, bench, .clap, .vst3, standalone app) and a
README; with --editor also a ui::Editor.

Without --external the product goes under products/<snake_name>/ of a Keel source checkout, and the
root build picks it up on the next configure. With --external it is a project of its own that finds
an installed Keel SDK with find_package(Keel) (docs/SDK.md), written to <dir>/<snake_name>/ (the
current directory by default): the same files from the same templates, with a CMakeLists.txt that
declares the project, finds the package and calls keel_configure_project() before the very same
targets. An installed SDK has no products/ tree, so there --external is required.

Placeholders: {{NAME}} (class), {{SNAKE}}, {{KEBAB}}, {{DISPLAY}}, {{NAMESPACE}}, {{ID}}, {{VENDOR}},
{{MODEL}} (registry name), {{STATE}}, {{KEEL_VERSION}} (major.minor of this Keel); blocks
`{{#EDITOR}}`/`{{#NO_EDITOR}}` follow --editor and `{{#EXTERNAL}}`/`{{#IN_TREE}}` follow --external."""
import re
from pathlib import Path

from .common import REPO_ROOT, CliError, snake

TEMPLATES = Path(__file__).resolve().parent.parent / "templates"

# (template, destination relative to the product directory); {kind} selects the model flavour.
FILES = [
    ("CMakeLists.txt.in", "CMakeLists.txt"),
    ("README.md.in", "README.md"),
    ("preview.py.in", "preview.py"),
    ("scenario_{kind}.json.in", "scenarios/preview.json"),
    ("model_{kind}.hpp.in", "include/{snake}/{snake}.hpp"),
    ("model_{kind}.cpp.in", "src/{snake}.cpp"),
    ("test_{kind}.cpp.in", "tests/{snake}_test.cpp"),
    ("bench_{kind}.cpp.in", "bench/{snake}_bench.cpp"),
    ("preset_{kind}_init.keelpreset.in", "presets/Init.keelpreset"),
    ("preset_{kind}_second.keelpreset.in", "presets/{second}.keelpreset"),
]
SECOND_PRESET = {"effect": "Warm", "instrument": "Pad"}
EDITOR_FILES = [
    ("editor.hpp.in", "include/{snake}/{snake}_editor.hpp"),
    ("editor.cpp.in", "src/{snake}_editor.cpp"),
    # That the editor follows the host's automation with no code in the product (ADR-0007).
    ("test_editor.cpp.in", "tests/{snake}_editor_test.cpp"),
]


def display_name(name: str) -> str:
    return re.sub(r"(?<=[a-z0-9])(?=[A-Z])|(?<=[A-Z])(?=[A-Z][a-z])", " ", name).replace("_", " ")


def in_checkout() -> bool:
    """Whether this command line runs from a Keel source checkout rather than from an installed SDK."""
    return (REPO_ROOT / "keel" / "base").is_dir() and (REPO_ROOT / "CMakeLists.txt").is_file()


def keel_version() -> str:
    """This Keel's version: the KEEL_VERSION_* macros of a checkout's platform.hpp, or an installed SDK's VERSION.

    A checkout reads the header rather than CMakeLists.txt because the header is the single source the
    root CMakeLists.txt itself parses (docs/SDK.md); an installed SDK reads the VERSION file the build
    wrote from it.
    """
    header = REPO_ROOT / "keel" / "base" / "include" / "keel" / "base" / "platform.hpp"
    if header.is_file():
        text = header.read_text(encoding="utf-8")
        parts = [re.findall(rf"^#define[ \t]+KEEL_VERSION_{p}[ \t]+([0-9]+)[ \t]*$", text, re.MULTILINE)
                 for p in ("MAJOR", "MINOR", "PATCH")]
        if all(len(found) == 1 for found in parts):
            return ".".join(found[0] for found in parts)
    version = REPO_ROOT / "VERSION"
    if version.is_file():
        return version.read_text(encoding="utf-8").strip()
    raise CliError(f"cannot tell which Keel this is: no KEEL_VERSION_* macros in {header} and no {version}")


def placeholders(args) -> dict:
    name = args.name
    if not re.match(r"^[A-Z][A-Za-z0-9]*$", name):
        raise CliError(f"the product name must be a PascalCase identifier (got '{name}')")
    sn = snake(name)
    kebab = sn.replace("_", "-")
    vendor = args.vendor
    vendor_id = re.sub(r"[^a-z0-9]+", "-", vendor.lower()).strip("-") or "example"
    upper = sn.upper()
    editor = bool(getattr(args, "editor", False))
    # A product pins the minor version it was written against: within 0.x that is where the
    # incompatible changes are allowed (docs/SDK.md).
    major_minor = ".".join(keel_version().split(".")[:2])
    return {
        "NAME": name,
        "SNAKE": sn,
        "SNAKE_UPPER": upper,
        "KEBAB": kebab,
        "DISPLAY": display_name(name),
        "NAMESPACE": args.namespace or sn,
        "ID": args.id or f"com.{vendor_id}.{kebab}",
        "VENDOR": vendor,
        "MODEL": f"{vendor_id}.{name}",
        "STATE": kebab,
        "KIND": args.kind,
        "SECOND_PRESET": SECOND_PRESET[args.kind],
        "KEEL_VERSION": major_minor,
        # The bundle and app calls take the editor through variables the CMake template sets.
        "EDITOR_ARGS": f"  ${{{upper}_EDITOR_ARGS}}\n" if editor else "",
        "EDITOR_LIBS": f" ${{{upper}_EDITOR_LIBS}}" if editor else "",
    }


def expand(template: str, values: dict, editor: bool, external: bool = False) -> str:
    def block(text, tag, keep):
        pattern = re.compile(r"\{\{#" + tag + r"\}\}\n?(.*?)\{\{/" + tag + r"\}\}\n?", re.S)
        return pattern.sub((lambda m: m.group(1)) if keep else "", text)

    text = block(template, "EDITOR", editor)
    text = block(text, "NO_EDITOR", not editor)
    text = block(text, "EXTERNAL", external)
    text = block(text, "IN_TREE", not external)
    for key, value in values.items():
        text = text.replace("{{" + key + "}}", value)
    leftover = re.search(r"\{\{[A-Z_#/]+\}\}", text)
    if leftover:
        raise CliError(f"unexpanded placeholder {leftover.group(0)} in a template")
    return text


def scaffold(args) -> Path:
    external = bool(getattr(args, "external", False))
    if not external and not in_checkout():
        raise CliError("this is an installed Keel SDK, which has no products/ tree: use --external (docs/SDK.md)")
    values = placeholders(args)
    if args.dir:
        root = Path(args.dir)
    else:
        root = Path.cwd() if external else REPO_ROOT / "products"
    product = root / values["SNAKE"]
    if product.exists() and any(product.iterdir()) and not args.force:
        raise CliError(f"{product} exists and is not empty (use --force to overwrite)")
    files = FILES + (EDITOR_FILES if args.editor else [])
    for template_name, destination in files:
        template = TEMPLATES / template_name.format(kind=args.kind)
        if not template.exists():
            raise CliError(f"missing template {template}")
        text = expand(template.read_text(encoding="utf-8"), values, args.editor, external)
        target = product / destination.format(snake=values["SNAKE"], second=values["SECOND_PRESET"])
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_text(text, encoding="utf-8", newline="\n")
    return product


def configure(parser, add_common):
    parser.add_argument("name", help="product class name in PascalCase (e.g. TapeDelay)")
    parser.add_argument("--kind", choices=["effect", "instrument"], default="effect")
    parser.add_argument("--editor", action="store_true", help="also generate a ui::Editor (needs KEEL_BUILD_UI)")
    parser.add_argument("--vendor", default="Example", help="vendor name (default Example)")
    parser.add_argument("--id", help="reverse-DNS product id (default com.<vendor>.<kebab-name>)")
    parser.add_argument("--namespace", help="C++ namespace (default: the snake_case name)")
    parser.add_argument("--external", action="store_true",
                        help="a project of its own that finds an installed Keel SDK (docs/SDK.md)")
    parser.add_argument("--dir", help="where the product directory goes (default: products/ of the checkout, "
                                      "or the current directory with --external)")
    parser.add_argument("--force", action="store_true", help="overwrite an existing, non-empty product directory")


def run(args):
    product = scaffold(args)
    values = placeholders(args)
    print(f"new: {values['DISPLAY']} ({args.kind}{', editor' if args.editor else ''}) under {product}")
    if getattr(args, "external", False):
        # From an installed SDK the prefix is known: this file is <prefix>/share/keel/tools/keel/keelcli.
        prefix = str(REPO_ROOT.parents[1]) if not in_checkout() else "<Keel SDK prefix>"
        print(f'  next: cmake -S "{product}" -B "{product / "build"}" -G "Ninja Multi-Config" -DCMAKE_PREFIX_PATH="{prefix}"')
        print(f'        cmake --build "{product / "build"}" --config Release; ctest --test-dir "{product / "build"}" -C Release')
    else:
        print("  next: re-run cmake configure, then build keel_" + values["SNAKE"] + "_tests, keel_" + values["SNAKE"] + "_clap, "
              "keel_" + values["SNAKE"] + "_vst3 and keel_" + values["SNAKE"] + "_app; `keel validate " + values["MODEL"] + "`")
    return 0
