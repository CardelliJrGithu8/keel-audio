"""Shared helpers of the keel command line: the repository, the build tree, the built tools."""
import hashlib
import json
import os
import subprocess
import sys
from pathlib import Path

REPO_ROOT = Path(os.environ.get("KEEL_ROOT", Path(__file__).resolve().parents[3]))
EXE = ".exe" if os.name == "nt" else ""


class CliError(Exception):
    """A user-facing failure: printed without a traceback, exit code 1."""


def build_dir(args) -> Path:
    """The build tree: --build-dir, else $KEEL_BUILD_DIR, else the MSVC preset's tree."""
    explicit = getattr(args, "build_dir", None) or os.environ.get("KEEL_BUILD_DIR")
    if explicit:
        return Path(explicit)
    local = os.environ.get("LOCALAPPDATA") or str(Path.home() / ".local")
    return Path(local) / "keel-build" / "win-msvc"


def config_of(args, default: str = "Release") -> str:
    value = getattr(args, "config", None) or os.environ.get("KEEL_CONFIG") or default
    return value


def tool(build: Path, config: str, subdir: str, name: str) -> Path:
    """`<build>/<subdir>/<config>/<name>` (multi-config generators); `<subdir>` may be empty."""
    base = build / subdir if subdir else build
    candidate = base / config / (name + EXE)
    if candidate.exists():
        return candidate
    single = base / (name + EXE)  # single-config generators
    return single if single.exists() else candidate


def render_tool(args, default_config: str = "Release") -> Path:
    path = tool(build_dir(args), config_of(args, default_config), "tools", "keel-render")
    if not path.exists():
        raise CliError(f"keel-render not found at {path}; build the keel_render_tool target first "
                       f'(cmake --build "{build_dir(args)}" --config {config_of(args, default_config)} --target keel_render_tool)')
    return path


def run(command, cwd=None, capture=False, check=True, env=None) -> subprocess.CompletedProcess:
    """Runs a command, streaming its output unless captured."""
    printable = " ".join(str(c) for c in command)
    if os.environ.get("KEEL_VERBOSE"):
        print(f"$ {printable}", file=sys.stderr)
    result = subprocess.run([str(c) for c in command], cwd=cwd, capture_output=capture, text=True, env=env)
    if check and result.returncode != 0:
        detail = (result.stderr or result.stdout or "").strip() if capture else ""
        raise CliError(f"command failed ({result.returncode}): {printable}" + (f"\n{detail}" if detail else ""))
    return result


def read_json(path: Path):
    with open(path, encoding="utf-8") as f:
        return json.load(f)


def write_json(path: Path, obj) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        json.dump(obj, f, indent=2)
        f.write("\n")


def sha256_of(path: Path) -> str:
    digest = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            digest.update(chunk)
    return digest.hexdigest()


def find_benches(build: Path, config: str) -> list:
    """Every benchmark executable of the build: modules, examples and products. Any `*_bench` counts: a
    product names its benchmark by its own target (High Wired Nerves' `highwirednerves_engine_bench`), which a
    `keel_*` glob never saw (their ask, 2026-09-19)."""
    found = []
    for subdir in ("", "examples", "products"):
        base = build / subdir if subdir else build
        for candidate in sorted(base.glob(f"{config}/*_bench{EXE}")):
            found.append(candidate)
        # Product trees: <build>/products/<name>/<config>/...
        if subdir == "products" and base.exists():
            for candidate in sorted(base.glob(f"*/{config}/*_bench{EXE}")):
                found.append(candidate)
    return found


def bundle_paths(build: Path, config: str, name: str) -> dict:
    """The plugin bundles and app of a product by its bundle name (the spec's name)."""
    plugins = build / "plugins" / config
    return {"clap": plugins / f"{name}.clap", "vst3": plugins / f"{name}.vst3"}


def snake(name: str) -> str:
    out = []
    for i, c in enumerate(name):
        if c.isupper() and i > 0 and (name[i - 1].islower() or (i + 1 < len(name) and name[i + 1].islower())):
            out.append("_")
        out.append(c.lower())
    text = "".join(out).replace("-", "_").replace(" ", "_")
    while "__" in text:
        text = text.replace("__", "_")
    return text
