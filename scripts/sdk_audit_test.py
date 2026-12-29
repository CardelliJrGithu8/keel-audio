"""The parts of the SDK audit that decide on their own what counts as a problem."""
import pathlib
import tempfile
import unittest

from sdk_audit import header_includes, version_records


class HeaderIncludes(unittest.TestCase):
    def test_disabled_ui_include_does_not_require_an_uninstalled_module(self):
        text = '#include <keel/base/roles.hpp>\n#if KEEL_HAS_UI\n#include <keel/ui/bind/binding.hpp>\n#endif\n'
        self.assertEqual(header_includes(text, True), [("<", "keel/base/roles.hpp")])
        self.assertEqual(len(header_includes(text, False)), 2)

    def test_unconditional_ui_and_unknown_conditions_are_still_checked(self):
        for text in ('#include <keel/ui/bind/binding.hpp>\n',
                     '#if ANOTHER_FEATURE\n#include <keel/ui/bind/binding.hpp>\n#endif\n',
                     '#if !KEEL_HAS_UI\n#include <keel/ui/bind/binding.hpp>\n#endif\n'):
            self.assertEqual(header_includes(text, True), [("<", "keel/ui/bind/binding.hpp")])

    def test_complex_guards_and_non_ui_includes_are_not_silently_ignored(self):
        text = '#if KEEL_HAS_UI\n#include <keel/ui/bind/binding.hpp>\n#else\n#include <keel/missing.hpp>\n#endif\n'
        self.assertEqual(len(header_includes(text, True)), 2)
        text = '#if KEEL_HAS_UI\n#include <keel/missing.hpp>\n#endif\n'
        self.assertEqual(header_includes(text, True), [("<", "keel/missing.hpp")])


def write_prefix(root: pathlib.Path, version_file: str, macros: tuple[str, str, str], package: str) -> pathlib.Path:
    """The three places an installed prefix records its version, and nothing else."""
    major, minor, patch = macros
    for relative, text in (
        ("share/keel/VERSION", version_file + "\n"),
        ("include/keel/base/platform.hpp",
         f"#pragma once\n#define KEEL_VERSION_MAJOR {major}\n#define KEEL_VERSION_MINOR {minor}\n"
         f"#define KEEL_VERSION_PATCH {patch}\n"),
        ("lib/cmake/Keel/KeelConfigVersion.cmake", f'set(PACKAGE_VERSION "{package}")\n'),
    ):
        path = root / relative
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(text, encoding="utf-8")
    return root


class VersionRecords(unittest.TestCase):
    """A prefix two releases wrote into must be refused rather than built against (docs/SDK.md)."""

    def test_a_prefix_that_agrees_with_itself_has_no_problem(self):
        with tempfile.TemporaryDirectory() as scratch:
            prefix = write_prefix(pathlib.Path(scratch), "0.1.0", ("0", "1", "0"), "0.1.0")
            records, problems = version_records(prefix)
            self.assertEqual(problems, [])
            self.assertEqual(set(records.values()), {"0.1.0"})
            self.assertEqual(len(records), 3, "all three records must be read, or the check compares nothing")

    def test_headers_left_behind_by_an_older_release_are_caught(self):
        # The install that matters: a 0.2.0 package and VERSION over 0.1.0 headers. The headers are what
        # a product compiles, so this is the mix that builds and then misbehaves.
        with tempfile.TemporaryDirectory() as scratch:
            prefix = write_prefix(pathlib.Path(scratch), "0.2.0", ("0", "1", "0"), "0.2.0")
            _, problems = version_records(prefix)
            self.assertEqual(len(problems), 1)
            self.assertIn("does not agree with itself", problems[0])
            self.assertIn("0.1.0", problems[0])
            self.assertIn("0.2.0", problems[0])

    def test_each_record_is_read_from_its_own_file(self):
        for version_file, macros, package in (("9.9.9", ("0", "1", "0"), "0.1.0"),
                                              ("0.1.0", ("0", "1", "0"), "9.9.9"),
                                              ("0.1.0", ("0", "1", "9"), "0.1.0")):
            with self.subTest(version_file=version_file, macros=macros, package=package):
                with tempfile.TemporaryDirectory() as scratch:
                    prefix = write_prefix(pathlib.Path(scratch), version_file, macros, package)
                    _, problems = version_records(prefix)
                    self.assertEqual(len(problems), 1, "a disagreement in any one record must be caught")

    def test_headers_that_do_not_say_which_keel_they_are_are_a_problem(self):
        with tempfile.TemporaryDirectory() as scratch:
            prefix = write_prefix(pathlib.Path(scratch), "0.1.0", ("0", "1", "0"), "0.1.0")
            header = prefix / "include/keel/base/platform.hpp"
            header.write_text("#pragma once\n#define KEEL_VERSION_MAJOR 0\n", encoding="utf-8")
            records, problems = version_records(prefix)
            self.assertEqual(len(problems), 1)
            self.assertIn("exactly once each", problems[0])
            self.assertNotIn("the KEEL_VERSION_* macros", records)


if __name__ == "__main__":
    unittest.main()
