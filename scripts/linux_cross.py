#!/usr/bin/env python3
"""Checks Keel's Linux build from a machine that is not Linux (docs/BUILDING.md, "Checking the Linux
build from Windows"; KR-05, KR-06 and KR-07 of 2026-12-13).

    linux_cross.py sysroot <dir>
        Builds an Ubuntu 24.04 (noble) amd64 sysroot in <dir>: glibc 2.39, libstdc++ 13 and the GCC
        runtime files, from the archive's own packages. Each package is the newest of noble,
        noble-updates and noble-security, and its SHA-256 is checked against the signed suite's index
        before it is unpacked. The packages are cached in <dir>/../debs.

    linux_cross.py build --sysroot <dir> --build-dir <dir> [--clang <bin dir>] [--config Guarded]
                         [--products] [-- <extra cmake arguments>]
        Configures with cmake/toolchains/linux-clang-cross.cmake and Ninja, builds everything with
        warnings as errors, then runs the tests that only read files - every plug-in module's export
        table (keel_plugin_module_exports) and the VST3 bundle layout - and nothing else, since
        nothing built here runs on this machine. Exit 0 when the build and those tests pass.

What this proves is that Keel compiles and links for Linux under Clang with glibc and libstdc++ 13,
warning-free, and that the plug-in modules are named, placed and export what a Linux host looks
for. It does not prove that anything runs on Linux: a claim about that needs a run on Linux.
Clang only: GCC does not cross-compile without a cross GCC, and the GCC check on Windows (MinGW
GCC 13, docs/BUILDING.md) is a separate run.

Windows needs no symbolic links: each link in a package becomes a copy of what it points at.
Packages compressed with zstd are unpacked through the system's bsdtar (Windows' own tar.exe),
because Python's tarfile reads zstd only from 3.14.
"""
import argparse
import hashlib
import io
import lzma
import os
import pathlib
import posixpath
import re
import shutil
import subprocess
import sys
import tarfile
import urllib.request

ARCHIVE = "http://archive.ubuntu.com/ubuntu"
SUITES = ["noble", "noble-updates", "noble-security"]
PACKAGES = ["libc6", "libc6-dev", "linux-libc-dev", "libstdc++-13-dev", "libgcc-13-dev",
            "libstdc++6", "libgcc-s1", "libcrypt-dev", "libcrypt1"]
REPO = pathlib.Path(__file__).resolve().parent.parent


def suite_index(suite: str) -> dict[str, list[dict[str, str]]]:
    url = f"{ARCHIVE}/dists/{suite}/main/binary-amd64/Packages.xz"
    with urllib.request.urlopen(url, timeout=120) as response:
        text = lzma.decompress(response.read()).decode("utf-8", "replace")
    packages: dict[str, list[dict[str, str]]] = {}
    for block in text.split("\n\n"):
        fields = {}
        for line in block.splitlines():
            if line and not line[0].isspace() and ":" in line:
                key, value = line.split(":", 1)
                fields[key] = value.strip()
        if "Package" in fields:
            packages.setdefault(fields["Package"], []).append(fields)
    return packages


def version_key(version: str) -> list:
    """Enough of Debian's ordering to pick the newest of one package's few candidates: numeric runs
    compare as numbers, and '~' sorts before anything."""
    return [(0, int(part)) if part.isdigit() else (1, part.replace("~", "\0"))
            for part in re.split(r"(\d+)", version)]


def unpack(deb: pathlib.Path, root: pathlib.Path, links: list[tuple[str, str]]) -> None:
    blob = deb.read_bytes()
    if blob[:8] != b"!<arch>\n":
        raise SystemExit(f"{deb.name}: not a Debian package")
    pos = 8
    while pos < len(blob):
        header = blob[pos:pos + 60]
        name = header[:16].decode().strip().rstrip("/")
        size = int(header[48:58].decode().strip())
        body = blob[pos + 60:pos + 60 + size]
        pos += 60 + size + (size & 1)
        if not name.startswith("data.tar"):
            continue
        if name.endswith(".zst"):
            tar_exe = shutil.which("tar") if os.name != "nt" else r"C:\Windows\System32\tar.exe"
            # bsdtar copies the archive it reads (@-) into a plain one tarfile can read.
            body = subprocess.run([tar_exe, "-c", "-f", "-", "--format", "pax", "@-"], input=body,
                                  capture_output=True, check=True).stdout
        with tarfile.open(fileobj=io.BytesIO(body)) as tar:
            for member in tar.getmembers():
                rel = member.name.lstrip("./")
                if not rel or rel.startswith(("usr/share/doc", "usr/share/man")):
                    continue
                dest = root / rel
                if member.isdir():
                    dest.mkdir(parents=True, exist_ok=True)
                elif member.issym():
                    links.append((rel, member.linkname))
                elif member.islnk():
                    links.append((rel, "/" + member.linkname.lstrip("./")))
                elif member.isfile():
                    dest.parent.mkdir(parents=True, exist_ok=True)
                    dest.write_bytes(tar.extractfile(member).read())


def resolve_links(root: pathlib.Path, links: list[tuple[str, str]]) -> list[tuple[str, str]]:
    # Links last, once their targets exist; a link to a link resolves on a later pass.
    for _ in range(4):
        pending = []
        for rel, target in links:
            dest = root / rel
            source = (root / target.lstrip("/")) if target.startswith("/") else dest.parent / target
            source = pathlib.Path(os.path.normpath(source))
            if source.is_dir():
                if not dest.exists():
                    shutil.copytree(source, dest)
            elif source.is_file():
                dest.parent.mkdir(parents=True, exist_ok=True)
                shutil.copyfile(source, dest)
            else:
                pending.append((rel, target))
        links = pending
    return links


def merge_usr(root: pathlib.Path) -> None:
    """glibc's linker scripts name /lib/x86_64-linux-gnu/libc.so.6 and /lib64/ld-linux-x86-64.so.2,
    and the linker looks for them under the sysroot. On Ubuntu /lib is a link to /usr/lib, which a
    package does not carry: copy each file a script names from usr/ to where the script looks."""
    lib = root / "usr/lib/x86_64-linux-gnu"
    for script in lib.glob("*.so"):
        head = script.read_bytes()[:4096]
        if b"GROUP" not in head and b"INPUT" not in head:
            continue
        for path in re.findall(rb"(?<![\w/])(/lib(?:64)?/[\w./+-]+)", head):
            wanted = root / path.decode().lstrip("/")
            supply = root / "usr" / path.decode().lstrip("/")
            if not wanted.exists() and supply.is_file():
                wanted.parent.mkdir(parents=True, exist_ok=True)
                shutil.copyfile(supply, wanted)


def make_sysroot(root: pathlib.Path) -> int:
    root.mkdir(parents=True, exist_ok=True)
    cache = root.parent / "debs"
    cache.mkdir(exist_ok=True)
    pool: dict[str, list[dict[str, str]]] = {}
    for suite in SUITES:
        for name, entries in suite_index(suite).items():
            pool.setdefault(name, []).extend(entries)
    links: list[tuple[str, str]] = []
    for name in PACKAGES:
        best = max(pool[name], key=lambda fields: version_key(fields["Version"]))
        deb = cache / posixpath.basename(best["Filename"])
        if not deb.exists():
            urllib.request.urlretrieve(f"{ARCHIVE}/{best['Filename']}", deb)
        digest = hashlib.sha256(deb.read_bytes()).hexdigest()
        if digest != best["SHA256"]:
            deb.unlink()
            raise SystemExit(f"{name}: SHA-256 {digest} is not the index's {best['SHA256']}")
        print(f"{name} {best['Version']} sha256 {digest}")
        unpack(deb, root, links)
    unresolved = resolve_links(root, links)
    merge_usr(root)
    # Links into what this sysroot leaves out (the sanitizer runtimes, mostly) stay unresolved.
    print(f"sysroot ready: {root} ({len(unresolved)} links into packages it does not hold)")
    return 0


def build(args: argparse.Namespace) -> int:
    toolchain = REPO / "cmake" / "toolchains" / "linux-clang-cross.cmake"
    configure = ["cmake", "-S", str(REPO), "-B", args.build_dir, "-G", "Ninja",
                 f"-DCMAKE_BUILD_TYPE={args.config}", f"-DCMAKE_TOOLCHAIN_FILE={toolchain.as_posix()}",
                 f"-DKEEL_LINUX_SYSROOT={pathlib.Path(args.sysroot).as_posix()}",
                 f"-DKEEL_BUILD_PRODUCTS={'ON' if args.products else 'OFF'}", *args.extra]
    if args.clang:
        configure.append(f"-DKEEL_LINUX_CLANG={pathlib.Path(args.clang).as_posix()}")
    # Two runs rather than one pattern with '|', which cmd (win-env.cmd) would read as a pipe.
    steps = [configure, ["ninja", "-C", args.build_dir, "-k", "0"]]
    steps += [["ctest", "--test-dir", args.build_dir, "-R", pattern, "--output-on-failure", "--no-tests=error"]
              for pattern in ("_exports$", "^keel_vst3_bundle_layout$")]
    env_cmd = [str(REPO / "scripts" / "win-env.cmd")] if os.name == "nt" else []
    for step in steps:
        print("+", " ".join(step), flush=True)
        if subprocess.run(env_cmd + step, stdin=subprocess.DEVNULL).returncode != 0:
            return 1
    return 0


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    sub = parser.add_subparsers(dest="command", required=True)
    make = sub.add_parser("sysroot")
    make.add_argument("dir")
    run = sub.add_parser("build")
    run.add_argument("--sysroot", required=True)
    run.add_argument("--build-dir", required=True)
    run.add_argument("--clang", help="the directory holding clang and clang++ (default: the PATH's)")
    run.add_argument("--config", default="Guarded")
    run.add_argument("--products", action="store_true", help="build products/ too")
    run.add_argument("extra", nargs="*", help="after --: more cmake arguments")
    args = parser.parse_args()
    if args.command == "sysroot":
        return make_sysroot(pathlib.Path(args.dir).resolve())
    return build(args)


if __name__ == "__main__":
    sys.exit(main())
