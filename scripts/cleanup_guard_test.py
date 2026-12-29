"""Unit tests of scripts/cleanup_guard.py (ctest: keel_cleanup_guard_test): a directory holding a
repository, a registered worktree inside or around it, what a protected account owns, and a plain
scratch directory. The worktree case is the one that asked for the guard - a worktree inside a
checkout's build folder (2026-09-23). The ownership cases run on a stand-in
for Windows' owner record, which no test can change; the record itself is read for real once."""
import os
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parent))

import cleanup_guard  # noqa: E402

PROTECTED = "WIN-TEST\\GuardedOffline"
PERSON = "WIN-TEST\\person"
cleanup_guard.PROTECTED_ACCOUNT_PREFIXES = ("guarded",)


def git(cwd: Path, *args: str) -> None:
    subprocess.run(["git", "-c", "user.name=keel", "-c", "user.email=keel@invalid", *args], cwd=cwd,
                   capture_output=True, text=True, check=True)


def owners(protected: tuple[Path, ...] = (), unknown: tuple[Path, ...] = ()):
    """A stand-in owner record: the protected account owns `protected`, nobody can say who owns `unknown`, and
    the person owns everything else."""
    def owner_of(path: Path) -> str | None:
        if path in unknown:
            return None
        return PROTECTED if path in protected else PERSON
    return owner_of


class DeletionHazard(unittest.TestCase):
    def test_a_plain_scratch_directory_may_go(self):
        with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as tmp:
            root = Path(tmp)
            (root / "staging" / "products" / "smoke_effect" / "build").mkdir(parents=True)
            self.assertIsNone(cleanup_guard.deletion_hazard(root / "staging", root))
            self.assertIsNone(cleanup_guard.deletion_hazard(root / "missing", root))

    def test_a_directory_holding_a_repository_may_not(self):
        with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as tmp:
            root = Path(tmp)
            # A clone registered with nothing gives itself away by its .git.
            (root / "EARTHQUAKE" / "Repository" / ".git").mkdir(parents=True)
            reason = cleanup_guard.deletion_hazard(root / "EARTHQUAKE", root)
            self.assertIsNotNone(reason)
            self.assertIn("holds a git repository", reason)
            # A .git FILE, which is what a worktree carries, counts as much as a directory.
            (root / "other" / "tree").mkdir(parents=True)
            (root / "other" / "tree" / ".git").write_text("gitdir: elsewhere\n", encoding="utf-8")
            self.assertIsNotNone(cleanup_guard.deletion_hazard(root / "other", root))
            # The scan has a depth, and says so: past it, nothing is seen.
            (root / "deep" / "a" / "b" / "c" / "d" / ".git").mkdir(parents=True)
            self.assertIsNone(cleanup_guard.deletion_hazard(root / "deep", root, depth=3))
            self.assertIsNotNone(cleanup_guard.deletion_hazard(root / "deep", root, depth=4))

    def test_a_registered_worktree_inside_or_around_may_not(self):
        with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as tmp:
            main = Path(tmp) / "Audio Framework"
            main.mkdir()
            git(main, "init", "-q")
            git(main, "commit", "-q", "--allow-empty", "-m", "start")
            (main / "build").mkdir()
            worktree = main / "build" / "ui-materials-worktree"
            git(main, "worktree", "add", "-q", "--detach", str(worktree))
            self.assertIn(worktree.resolve(), cleanup_guard.registered_worktrees(main))
            # The folder that holds it: named for the worktree, not merely for lying in the checkout.
            reason = cleanup_guard.deletion_hazard(main / "build", main)
            self.assertIsNotNone(reason)
            self.assertIn("contains the git worktree", reason)
            self.assertIn("ui-materials-worktree", reason)
            # A folder inside a worktree is part of somebody's tree too, named by the innermost worktree:
            # the checkout around it would hide whose it is.
            inside = worktree / "scratch"
            inside.mkdir()
            reason = cleanup_guard.deletion_hazard(inside, main)
            self.assertIsNotNone(reason)
            self.assertIn("lies inside the git worktree", reason)
            self.assertIn("ui-materials-worktree", reason)
            # However the path is written: Windows' device forms name the same folder.
            if os.name == "nt":
                for form in ("\\\\?\\", "\\\\.\\"):
                    reason = cleanup_guard.deletion_hazard(Path(form + str(inside.resolve())), main)
                    self.assertIsNotNone(reason, form)
                    self.assertIn("lies inside the git worktree", reason)
                    self.assertIn("ui-materials-worktree", reason)
            # And a scratch folder outside every tree is still free to go.
            outside = Path(tmp) / "keel sdk upgrade"
            outside.mkdir()
            self.assertIsNone(cleanup_guard.deletion_hazard(outside, main))

    def test_a_folder_that_cannot_be_listed_is_not_taken_for_empty(self):
        with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as tmp:
            root = Path(tmp).resolve()
            locked = root / "staging" / "locked"
            locked.mkdir(parents=True)
            listing = os.scandir

            def scandir(path):
                if Path(path) == locked:
                    raise PermissionError(13, "Access is denied")
                return listing(path)
            with mock.patch.object(cleanup_guard.os, "scandir", scandir):
                reason = cleanup_guard.deletion_hazard(root / "staging", root, owner_of=owners())
            self.assertIsNotNone(reason)
            self.assertIn("cannot be listed", reason)

    def test_a_folder_inside_a_clone_nobody_registered_may_not_go(self):
        with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as tmp:
            root = Path(tmp).resolve()
            # A copy of a clone - a backup of uncommitted work is one - is
            # registered with nothing, and ownership says nothing about it.
            copy = root / "Backups" / "Repository - copy, do not build or edit"
            (copy / ".git" / "objects").mkdir(parents=True)
            (copy / "products" / "earthquake").mkdir(parents=True)
            for inside in (copy / "products", copy / "products" / "earthquake", copy / ".git", copy / ".git" / "objects"):
                reason = cleanup_guard.deletion_hazard(inside, root, owner_of=owners())
                self.assertIsNotNone(reason, inside)
                self.assertIn("lies inside the git repository", reason)
            self.assertIn("holds a git repository", cleanup_guard.deletion_hazard(root / "Backups", root, owner_of=owners()))

    def test_a_file_is_judged_by_its_owner_and_not_listed(self):
        with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as tmp:
            root = Path(tmp).resolve()
            note = root / "results.json"
            note.write_text("{}", encoding="utf-8")
            self.assertIsNone(cleanup_guard.deletion_hazard(note, root, owner_of=owners()))
            reason = cleanup_guard.deletion_hazard(note, root, owner_of=owners(protected=(note,)))
            self.assertIsNotNone(reason)
            self.assertIn("GuardedOffline", reason)

    def test_what_vanishes_while_it_is_read_is_no_reason(self):
        with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as tmp:
            root = Path(tmp).resolve()
            staging = root / "keel sdk smoke"
            (staging / "build" / "logs").mkdir(parents=True)
            gone = staging / "results.tmp"
            gone.write_text("", encoding="utf-8")

            # Another run of the same script clears both while this one reads them.
            def owner_of(path: Path) -> str | None:
                if path == gone:
                    gone.unlink()
                    return None
                if path == staging / "build":
                    shutil.rmtree(path)
                return PERSON
            self.assertIsNone(cleanup_guard.deletion_hazard(staging, root, owner_of=owner_of))

    @unittest.skipUnless(os.name == "nt", "MAX_PATH is Windows'")
    def test_a_path_past_max_path_is_read_as_the_folder_it_names(self):
        with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as tmp:
            root = Path(tmp).resolve()
            deep = Path("\\\\?\\" + str(root)) / ("x" * 100) / ("y" * 100) / ("z" * 100)
            os.makedirs(deep / ".git")
            os.makedirs(deep / "products")
            try:
                plain = Path(str(deep)[4:])
                self.assertGreater(len(str(plain)), 260)
                reason = cleanup_guard.deletion_hazard(plain, root, owner_of=owners())
                self.assertIsNotNone(reason)
                self.assertIn("holds a git repository", reason)
                reason = cleanup_guard.deletion_hazard(plain / "products", root, owner_of=owners())
                self.assertIsNotNone(reason)
                self.assertIn("lies inside the git repository", reason)
            finally:
                shutil.rmtree("\\\\?\\" + str(root / ("x" * 100)))

    @unittest.skipUnless(os.name == "nt", "junctions are Windows'")
    def test_a_link_is_not_entered_because_deleting_the_folder_does_not_enter_it(self):
        import _winapi
        with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as tmp:
            root = Path(tmp).resolve()
            clone = root / "somebody's clone"
            (clone / ".git").mkdir(parents=True)
            staging = root / "staging"
            staging.mkdir()
            _winapi.CreateJunction(str(clone), str(staging / "link"))
            self.assertIsNone(cleanup_guard.deletion_hazard(staging, root))
            # A link that points nowhere any more is no unknown folder either.
            (root / "moved").mkdir()
            _winapi.CreateJunction(str(root / "moved"), str(staging / "dangling"))
            (root / "moved").rmdir()
            self.assertIsNone(cleanup_guard.deletion_hazard(staging, root, owner_of=owners()))
            # What the guard assumes, shown: deleting the folder removes the links, not what they reach.
            shutil.rmtree(staging)
            self.assertTrue((clone / ".git").is_dir())


class ProtectedOwnership(unittest.TestCase):
    def test_what_a_protected_account_owns_may_not_go_nor_what_holds_it_nor_anything_inside_it(self):
        with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as tmp:
            root = Path(tmp).resolve()
            product = root / "Velocity Magnet"
            protected = product / "Development"
            (protected / "build").mkdir(parents=True)
            (product / "Builds").mkdir()
            record = owners(protected=(protected,))
            reason = cleanup_guard.deletion_hazard(protected, root, owner_of=record)
            self.assertIsNotNone(reason)
            self.assertIn("GuardedOffline", reason)
            # The product folder holds it: that is the protected work going with it.
            reason = cleanup_guard.deletion_hazard(product, root, owner_of=record)
            self.assertIsNotNone(reason)
            self.assertIn("Development", reason)
            # A folder inside it is in the protected place whoever owns that folder.
            reason = cleanup_guard.deletion_hazard(protected / "build", root, owner_of=record)
            self.assertIsNotNone(reason)
            self.assertIn("lies inside", reason)
            # Beside it, nothing protected: free to go.
            self.assertIsNone(cleanup_guard.deletion_hazard(product / "Builds", root, owner_of=record))

    def test_a_file_counts_as_much_as_a_folder_as_deep_as_the_scan_reaches(self):
        with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as tmp:
            root = Path(tmp).resolve()
            deep = root / "deep" / "a" / "b" / "c" / "d"
            deep.mkdir(parents=True)
            script = deep / "verify-hybrid.ps1"
            script.write_text("", encoding="utf-8")
            record = owners(protected=(script,))
            self.assertIsNone(cleanup_guard.deletion_hazard(root / "deep", root, depth=3, owner_of=record))
            reason = cleanup_guard.deletion_hazard(root / "deep", root, depth=4, owner_of=record)
            self.assertIsNotNone(reason)
            self.assertIn("verify-hybrid.ps1", reason)

    def test_an_owner_windows_cannot_name_is_not_taken_for_nobody(self):
        with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as tmp:
            root = Path(tmp).resolve()
            staging = root / "staging"
            staging.mkdir()
            (staging / "left.txt").write_text("", encoding="utf-8")
            reason = cleanup_guard.deletion_hazard(staging, root, owner_of=owners(unknown=(staging / "left.txt",)))
            self.assertIsNotNone(reason)
            self.assertIn("cannot say who owns", reason)
            # Above the folder only a protected account counts: an unreadable parent is no reason.
            self.assertIsNone(cleanup_guard.deletion_hazard(staging, root, owner_of=owners(unknown=(root,))))

    def test_a_script_a_protected_account_runs_itself_may_clear_what_its_own_account_made(self):
        with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as tmp:
            root = Path(tmp).resolve()
            staging = root / "staging"
            staging.mkdir()
            record = owners(protected=(staging,))
            with mock.patch.object(cleanup_guard, "RUNNING_ACCOUNT", PROTECTED.lower()):
                self.assertIsNone(cleanup_guard.deletion_hazard(staging, root, owner_of=record))
            # Another protected account is still somebody else's.
            with mock.patch.object(cleanup_guard, "RUNNING_ACCOUNT", "WIN-TEST\\GuardedOnline"):
                self.assertIsNotNone(cleanup_guard.deletion_hazard(staging, root, owner_of=record))

    @unittest.skipUnless(os.name == "nt", "Windows keeps the owner record the guard reads")
    def test_the_running_account_is_named_as_an_owner_is(self):
        # The two are compared whole, so both must be DOMAIN\name alike.
        with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as tmp:
            owner = cleanup_guard.file_owner(Path(tmp).resolve())
            running = cleanup_guard.RUNNING_ACCOUNT
            self.assertIsNotNone(owner)
            self.assertIsNotNone(running)
            if owner.rpartition("\\")[2].casefold() != running.rpartition("\\")[2].casefold():
                self.skipTest(f"a new folder belongs to {owner}, not to {running} who made it (elevated, or a "
                              "service): there is no pair to compare here")
            self.assertEqual(owner.casefold(), running.casefold())

    @unittest.skipUnless(os.name == "nt", "Windows keeps the owner record the guard reads")
    def test_the_real_record_names_an_owner_in_the_form_the_guard_compares(self):
        with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as tmp:
            root = Path(tmp).resolve()
            owner = cleanup_guard.file_owner(root)
            self.assertIsNotNone(owner)
            self.assertIn("\\", owner)
            self.assertFalse(cleanup_guard.is_protected_account(owner))
            self.assertIsNone(cleanup_guard.file_owner(root / "missing"))
            # Past MAX_PATH, which this machine has not enabled: still read, and still listed.
            long = Path("\\\\?\\" + str(root)) / ("x" * 100) / ("y" * 100) / ("z" * 100)
            os.makedirs(long)
            try:
                plain = Path(str(long)[4:])
                self.assertGreater(len(str(plain)), 260)
                self.assertIsNotNone(cleanup_guard.file_owner(plain))
                self.assertIsNone(cleanup_guard.deletion_hazard(root, root))
            finally:
                shutil.rmtree("\\\\?\\" + str(root / ("x" * 100)))


if __name__ == "__main__":
    unittest.main(argv=[__file__], verbosity=2)
