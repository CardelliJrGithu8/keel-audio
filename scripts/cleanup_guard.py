r"""Before a script deletes a directory: does it hold anybody's work?

Several sessions and another agent share this machine and one repository, and some of their work
lives in places a scratch directory can be pointed at: Codex's worktree sits inside the main
checkout's build folder, and its EARTHQUAKE clone is a repository of its own that is no worktree of
ours (2026-09-23; the owner asked every session never to destroy that work). A script that deletes
its staging directory must therefore not be able to delete one of those, however the path is
written: a `\\?\` or `\\.\` form and a path past MAX_PATH are read as the folder they name.

`deletion_hazard(path, repo)` names the reason `path` must not be deleted, or returns None:
- `path` is a registered worktree of `repo`'s repository, lies inside one, or contains one;
- a folder above `path` holds `.git`: it lies inside a repository, which catches a clone that is
  registered with nothing, a copy of one, and a repository's own `.git` folder;
- on Windows, `path` lies inside a folder that an account Codex works under owns (`CodexSandbox...`,
  the mark the owner's CLAUDE.md gives Codex's work), or it, or anything in it within `depth` levels
  of subfolders, is owned by such an account or by one Windows cannot name;
- it holds a `.git` entry (a file or a directory) within `depth` levels of subfolders;
- a folder in that range cannot be listed, so what it holds is unknown.
The walk does not enter a junction or a symbolic link, because `shutil.rmtree` does not: deleting
the folder removes the link and not what it points at. Something that disappears while it is being
read is no reason: another run of the same script may be clearing it.
The scripts' own staging never holds any of these: `keel new` makes no repository, and everything
in it was made by the script that deletes it. Ownership only ever proves that something IS Codex's:
Codex also overwrites files in place, which keeps their old owner - its worktree in the build folder
is owned by the person - so the worktree and repository checks stay. A script Codex runs itself may
clear what its own account made; the guard keeps Claude's scripts off Codex's work, not Codex's.

`python scripts/cleanup_guard.py <folder>...` prints what the guard says about each folder and
deletes nothing.
"""
from __future__ import annotations

import os
import subprocess
import sys
from collections.abc import Callable
from pathlib import Path

# The accounts Codex works under, by the start of their names: CodexSandboxOffline on 2026-09-23.
CODEX_ACCOUNT_PREFIX = "codexsandbox"

# A path's owner as DOMAIN\name, or None when it cannot be read.
OwnerLookup = Callable[[Path], str | None]


def _extended(path: Path | str) -> str:
    """`path` as Windows reads it past MAX_PATH, which a build tree can reach on a machine that has not
    enabled long paths (this one had not, 2026-09-24): `\\\\?\\` in front of an absolute path."""
    text = str(path)
    if os.name == "nt" and len(text) >= 240 and not text.startswith("\\\\"):
        return "\\\\?\\" + text
    return text


def _plain(path: Path | str) -> Path:
    """`path` without a `\\\\?\\` or `\\\\.\\` device prefix in front of a drive or a share, so that it
    names a folder as git does and compares equal to it."""
    text = str(path)
    if len(text) > 4 and text[:4] in ("\\\\?\\", "\\\\.\\"):
        rest = text[4:]
        if rest[:4].upper() == "UNC\\":
            return Path("\\\\" + rest[4:])
        if len(rest) >= 2 and rest[1] == ":":
            return Path(rest)
    return Path(text)


def _resolved(path: Path | str) -> Path:
    """The real absolute path `path` names - links and short names read through where it exists,
    past MAX_PATH too - in its plain form."""
    return _plain(Path(_extended(_plain(path).absolute())).resolve())


def _is_link(entry: os.DirEntry) -> bool:
    """A symbolic link or a junction, which `shutil.rmtree` removes without entering."""
    if entry.is_symlink():
        return True
    is_junction = getattr(entry, "is_junction", None)
    return bool(is_junction is not None and is_junction())


def registered_worktrees(repo: Path) -> list[Path]:
    """Every worktree of the repository `repo` belongs to, the main checkout included; empty when git
    or the repository is not there to ask."""
    try:
        listed = subprocess.run(["git", "-C", str(repo), "worktree", "list", "--porcelain"],
                                capture_output=True, text=True, timeout=60)
    except (OSError, subprocess.SubprocessError):
        return []
    if listed.returncode != 0:
        return []
    return [_resolved(line[len("worktree "):]) for line in listed.stdout.splitlines() if line.startswith("worktree ")]


if os.name == "nt":
    import ctypes
    from ctypes import wintypes

    _advapi32 = ctypes.WinDLL("advapi32", use_last_error=True)
    _kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
    _secur32 = ctypes.WinDLL("secur32", use_last_error=True)
    _advapi32.GetNamedSecurityInfoW.argtypes = [
        wintypes.LPCWSTR, ctypes.c_int, wintypes.DWORD, ctypes.POINTER(ctypes.c_void_p),
        ctypes.POINTER(ctypes.c_void_p), ctypes.POINTER(ctypes.c_void_p), ctypes.POINTER(ctypes.c_void_p),
        ctypes.POINTER(ctypes.c_void_p)]
    _advapi32.GetNamedSecurityInfoW.restype = wintypes.DWORD
    _advapi32.GetLengthSid.argtypes = [ctypes.c_void_p]
    _advapi32.GetLengthSid.restype = wintypes.DWORD
    _advapi32.LookupAccountSidW.argtypes = [
        wintypes.LPCWSTR, ctypes.c_void_p, wintypes.LPWSTR, ctypes.POINTER(wintypes.DWORD), wintypes.LPWSTR,
        ctypes.POINTER(wintypes.DWORD), ctypes.POINTER(wintypes.DWORD)]
    _advapi32.LookupAccountSidW.restype = wintypes.BOOL
    _kernel32.LocalFree.argtypes = [ctypes.c_void_p]
    _kernel32.LocalFree.restype = ctypes.c_void_p
    _secur32.GetUserNameExW.argtypes = [ctypes.c_int, wintypes.LPWSTR, ctypes.POINTER(wintypes.ULONG)]
    _secur32.GetUserNameExW.restype = wintypes.BOOLEAN
    _SE_FILE_OBJECT = 1
    _OWNER_SECURITY_INFORMATION = 0x1
    _NAME_SAM_COMPATIBLE = 2
    _account_names: dict[bytes, str | None] = {}

    def _account_name(sid: int) -> str | None:
        """DOMAIN\\name for a security identifier, looked up once per identifier; None when Windows
        cannot name it (an account since deleted)."""
        key = ctypes.string_at(sid, _advapi32.GetLengthSid(sid))
        if key not in _account_names:
            name_size, domain_size, use = wintypes.DWORD(0), wintypes.DWORD(0), wintypes.DWORD(0)
            _advapi32.LookupAccountSidW(None, sid, None, ctypes.byref(name_size), None, ctypes.byref(domain_size),
                                        ctypes.byref(use))
            name = ctypes.create_unicode_buffer(max(name_size.value, 1))
            domain = ctypes.create_unicode_buffer(max(domain_size.value, 1))
            named = _advapi32.LookupAccountSidW(None, sid, name, ctypes.byref(name_size), domain,
                                                ctypes.byref(domain_size), ctypes.byref(use))
            _account_names[key] = (f"{domain.value}\\{name.value}" if domain.value else name.value) if named else None
        return _account_names[key]

    def file_owner(path: Path) -> str | None:
        """The account that owns the entry at `path`, as DOMAIN\\name - for a junction its own owner, not
        its target's (measured 2026-09-24); None when Windows cannot say. It only reads."""
        owner = ctypes.c_void_p()
        descriptor = ctypes.c_void_p()
        if _advapi32.GetNamedSecurityInfoW(_extended(path), _SE_FILE_OBJECT, _OWNER_SECURITY_INFORMATION, ctypes.byref(owner),
                                           None, None, None, ctypes.byref(descriptor)) != 0:
            return None
        try:
            return _account_name(owner.value) if owner.value else None
        finally:
            _kernel32.LocalFree(descriptor)

    def _running_account() -> str | None:
        size = wintypes.ULONG(0)
        _secur32.GetUserNameExW(_NAME_SAM_COMPATIBLE, None, ctypes.byref(size))
        buffer = ctypes.create_unicode_buffer(size.value + 1)
        if not _secur32.GetUserNameExW(_NAME_SAM_COMPATIBLE, buffer, ctypes.byref(size)):
            return None
        return buffer.value

    # The account running this script, whose own files are never someone else's work.
    RUNNING_ACCOUNT: str | None = _running_account()
else:
    # Elsewhere there is no owner record to read, and the ownership checks are skipped.
    file_owner = None
    RUNNING_ACCOUNT = None


def is_codex_account(owner: str) -> bool:
    """Whether `owner` (DOMAIN\\name) is an account Codex works under, other than the one running this."""
    if RUNNING_ACCOUNT is not None and owner.casefold() == RUNNING_ACCOUNT.casefold():
        return False
    return owner.rpartition("\\")[2].casefold().startswith(CODEX_ACCOUNT_PREFIX)


def _ownership_hazard(path: Path, owner_of: OwnerLookup) -> str | None:
    owner = owner_of(path)
    if owner is None:
        if not os.path.lexists(_extended(path)):
            return None  # gone since it was listed
        return f"Windows cannot say who owns {path}, so it may be anybody's"
    if is_codex_account(owner):
        return f"{path} belongs to {owner}, an account Codex works under"
    return None


def _hazard_within(target: Path, depth: int, owner_of: OwnerLookup | None) -> str | None:
    """The first reason found at `target` or within `depth` levels of subfolders below it: an owner
    that is Codex's or unknown, a `.git` entry, or a folder that cannot be listed. Links are not entered."""
    if owner_of is not None:
        reason = _ownership_hazard(target, owner_of)
        if reason is not None:
            return reason
    if not os.path.isdir(_extended(target)):
        return None  # a file holds nothing
    pending = [(target, 0)]
    while pending:
        folder, level = pending.pop()
        try:
            entries = list(os.scandir(_extended(folder)))
        except OSError as error:
            if not os.path.lexists(_extended(folder)):
                continue  # gone since it was listed
            return f"{folder} cannot be listed ({error.strerror or error}), so what it holds is unknown"
        for entry in entries:
            path = _plain(entry.path)
            if entry.name.casefold() == ".git":
                return f"it holds a git repository ({path})"
            if owner_of is not None:
                reason = _ownership_hazard(path, owner_of)
                if reason is not None:
                    return reason
            if level < depth and entry.is_dir(follow_symlinks=False) and not _is_link(entry):
                pending.append((path, level + 1))
    return None


def deletion_hazard(path: Path, repo: Path, depth: int = 3, owner_of: OwnerLookup | None = None) -> str | None:
    """Why `path` must not be deleted, or None when nothing here says it holds anybody's work.
    `owner_of` reads a path's owner; it defaults to Windows' own record, and a test hands in another."""
    target = _resolved(path)
    if not os.path.lexists(_extended(target)):
        return None
    owner_of = owner_of or file_owner
    worktrees = registered_worktrees(repo)
    # A worktree it contains is named first: the main checkout is a worktree too, so a folder inside
    # it that also holds another (Codex's, in its build folder) would otherwise hide the real stake.
    for worktree in worktrees:
        if worktree == target or worktree.is_relative_to(target):
            return f"it contains the git worktree {worktree}"
    around = [worktree for worktree in worktrees if target.is_relative_to(worktree)]
    if around:
        # The innermost names the stake: Codex's worktree lies inside the main checkout's build folder.
        return f"it lies inside the git worktree {max(around, key=lambda worktree: len(worktree.parts))}"
    for folder in target.parents:
        if os.path.lexists(_extended(folder / ".git")):
            return f"it lies inside the git repository at {folder}"
    if owner_of is not None:
        # Above the folder only Codex's own mark counts: a drive's root may well be unreadable.
        for folder in target.parents:
            owner = owner_of(folder)
            if owner is not None and is_codex_account(owner):
                return f"it lies inside {folder}, which belongs to {owner}, an account Codex works under"
    return _hazard_within(target, depth, owner_of)


def main(names: list[str]) -> int:
    """Print what the guard says about each folder named, deleting nothing; 1 when any is refused."""
    if hasattr(sys.stdout, "reconfigure"):
        sys.stdout.reconfigure(errors="backslashreplace")
    repo = Path(__file__).resolve().parent.parent
    refused = False
    for name in names:
        hazard = deletion_hazard(Path(name), repo)
        refused = refused or hazard is not None
        print(f"{name}: " + (f"refused - {hazard}" if hazard is not None else "nothing found that forbids deleting it"))
    return 1 if refused else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
