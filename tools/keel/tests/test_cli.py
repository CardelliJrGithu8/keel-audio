"""Unit tests of the keel command line (ctest: keel_cli_tests). The tests that need built tools
(keel-render) find them through KEEL_BUILD_DIR / KEEL_CONFIG and skip when they are missing."""
import contextlib
import io
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import unittest
import zipfile
from pathlib import Path
from unittest import mock

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent))

from keelcli import cmd_docs, cmd_embed, cmd_new, cmd_profile, mdrender  # noqa: E402
from keelcli.common import EXE, REPO_ROOT, build_dir, config_of, snake, tool  # noqa: E402
from keelcli.main import main  # noqa: E402


def keel_major_minor_from_header():
    """The version a scaffolded product should pin, read here rather than through cmd_new.

    Keel declares its version in exactly one place, keel/base/platform.hpp (docs/SDK.md,
    Compatibility). Asking cmd_new.keel_version() what it thinks would only prove the scaffolder
    agrees with itself; reading the header is what makes the assertion mean something.
    """
    text = (REPO_ROOT / "keel" / "base" / "include" / "keel" / "base" / "platform.hpp").read_text(encoding="utf-8")
    found = [re.findall(rf"^#define[ \t]+KEEL_VERSION_{part}[ \t]+([0-9]+)[ \t]*$", text, re.MULTILINE)
             for part in ("MAJOR", "MINOR")]
    assert all(len(matches) == 1 for matches in found), "platform.hpp must declare the version exactly once"
    return ".".join(matches[0] for matches in found)


def run_cli(*argv):
    out = io.StringIO()
    with contextlib.redirect_stdout(out):
        code = main(list(argv))
    return code, out.getvalue()


def openssl_program():
    """OpenSSL, for a throwaway certificate: on PATH, or the copy Git for Windows carries."""
    found = shutil.which("openssl")
    if found:
        return found
    for base in (os.environ.get("ProgramFiles"), os.environ.get("ProgramW6432")):
        candidate = Path(base) / "Git" / "usr" / "bin" / "openssl.exe" if base else None
        if candidate is not None and candidate.is_file():
            return str(candidate)
    return None


def throwaway_certificate(folder: Path):
    """A self-signed code-signing certificate in a PFX file without a password, and its SHA-1 thumbprint.
    It exists in `folder` only: nothing is added to any certificate store."""
    openssl = openssl_program()

    # Relative names inside the folder: a native OpenSSL reads its arguments in the ANSI code page, which
    # cannot spell every folder's path (these tests' folders carry a CJK character on purpose).
    def run_openssl(*arguments, text=False):
        return subprocess.run([openssl, *arguments], cwd=folder, check=True, capture_output=True, text=text)

    run_openssl("req", "-x509", "-newkey", "rsa:2048", "-sha256", "-days", "2", "-nodes",
                "-subj", "/CN=Keel Test Signing (throwaway)", "-addext", "extendedKeyUsage=codeSigning",
                "-addext", "keyUsage=digitalSignature", "-keyout", "key.pem", "-out", "certificate.pem")
    run_openssl("pkcs12", "-export", "-inkey", "key.pem", "-in", "certificate.pem", "-out", "throwaway.pfx",
                "-passout", "pass:", "-keypbe", "PBE-SHA1-3DES", "-certpbe", "PBE-SHA1-3DES", "-macalg", "sha1")
    fingerprint = run_openssl("x509", "-in", "certificate.pem", "-noout", "-fingerprint", "-sha1", text=True).stdout
    return folder / "throwaway.pfx", fingerprint.split("=", 1)[1].strip().replace(":", "").upper()


def signtool_can_use_a_certificate_file(folder: Path, pfx: Path, program: Path):
    """Whether this Windows account lets signtool use a certificate file's private key at all, asked of signtool
    directly with the least it needs, and why not when it cannot.

    A sandboxed account could not on 2026-09-27: for a certificate file made a moment before, signtool answered "No
    certificates were found that met all the given criteria" on all four legs of its gate, because loading a
    file's private key needs a key store the account does not have. A keel sign test there tests the account, not
    keel. Where signtool alone manages and keel sign fails, the failure is keel's and still fails."""
    from keelcli import signing
    probe = folder / "signtool-probe.exe"
    shutil.copyfile(program, probe)
    result = subprocess.run([str(signing.find_signtool()), "sign", "/fd", "SHA256", "/f", str(pfx), "/p", "", str(probe)],
                            capture_output=True, text=True)
    return result.returncode == 0, f"{result.stdout} {result.stderr}".strip()


class Naming(unittest.TestCase):
    def test_snake_and_display(self):
        self.assertEqual(snake("TapeDelay"), "tape_delay")
        self.assertEqual(snake("FFTFreeze"), "fft_freeze")
        self.assertEqual(snake("Keel Poly Synth"), "keel_poly_synth")
        self.assertEqual(cmd_new.display_name("TapeDelay"), "Tape Delay")
        self.assertEqual(cmd_new.display_name("FFTFreeze"), "FFT Freeze")


class MarkdownRenderer(unittest.TestCase):
    SAMPLE = "# Title\n\nSome *text* with `code` and a [link](docs/OTHER.md#part).\n\n## Section\n\n" \
             "| a | b |\n|---|---|\n| 1 | `x|y` |\n\n- one\n  - nested\n- two\n\n```cpp\nint x = 1 < 2;\n```\n"

    def test_renders_headings_tables_lists_and_code(self):
        html, headings = mdrender.render(self.SAMPLE, lambda target: target.replace(".md", ".html"))
        self.assertEqual(headings[0], (1, "Title", "title"))
        self.assertEqual(headings[1][2], "section")
        self.assertIn('<h2 id="section">Section</h2>', html)
        self.assertIn("<em>text</em>", html)
        self.assertIn("<code>code</code>", html)
        self.assertIn('href="docs/OTHER.html#part"', html)
        self.assertIn("<td><code>x|y</code></td>", html)
        self.assertIn("<ul><li>one<ul><li>nested</li></ul></li><li>two</li></ul>", html)
        self.assertIn('<pre><code class="language-cpp">int x = 1 &lt; 2;</code></pre>', html)


class Embed(unittest.TestCase):
    def test_generates_a_sorted_table(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "b.bin").write_bytes(bytes(range(40)))
            (root / "a.txt").write_bytes(b"")
            hpp, cpp = cmd_embed.generate("ui_assets", [root / "b.bin", root / "a.txt"], root)
            self.assertIn("namespace keel::resources::ui_assets", hpp)
            self.assertIn("const Entry* find(std::string_view name) noexcept;", hpp)
            self.assertLess(cpp.index('{"a.txt"'), cpp.index('{"b.bin"'))
            self.assertIn('{"b.bin", k0_b, 40u}', cpp)
            self.assertIn('{"a.txt", k1_a, 0u}', cpp)
            self.assertIn("return 2u;", cpp)
            code, out = run_cli("embed", "ui_assets", str(root / "b.bin"), "--out", str(root / "gen"))
            self.assertEqual(code, 0)
            self.assertTrue((root / "gen" / "ui_assets.hpp").exists())
            self.assertTrue((root / "gen" / "ui_assets.cpp").exists())

    def test_takes_files_from_a_list(self):
        # keel_embed_resources passes every file this way (cmake/keel_resources.cmake says why).
        # The list is UTF-8 whatever the code page; the lines hold spaces and a non-ASCII name,
        # end in CRLF and LF, and one is blank; arguments come first, then the list.
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            folder = root / "Factory Presets"
            folder.mkdir()
            names = ["Glass Freeze.keelpreset", "Café Noir.keelpreset", "Aura.keelpreset"]
            for index, name in enumerate(names):
                (folder / name).write_bytes(bytes([index]) * (index + 1))
            listed = f"{folder / names[0]}\r\n\n{folder / names[1]}\n"
            (root / "presets.files").write_bytes(("﻿" + listed).encode("utf-8"))
            code, out = run_cli("embed", "presets", str(folder / names[2]), "--files-from", str(root / "presets.files"),
                                "--out", str(root / "gen"))
            self.assertEqual(code, 0, out)
            self.assertIn("embed: 3 file(s)", out)
            cpp = (root / "gen" / "presets.cpp").read_text(encoding="ascii")
            self.assertIn("return 3u;", cpp)
            self.assertIn('{"Glass Freeze.keelpreset", k1_glass_freeze, 1u}', cpp)
            self.assertIn('{"Aura.keelpreset", k0_aura, 3u}', cpp)
            # A name that is not ASCII is its UTF-8 bytes as octal escapes (never greedy, unlike \x),
            # in the table and in the comment above its array.
            self.assertIn('{"Caf\\303\\251 Noir.keelpreset", k2_', cpp)
            self.assertIn('// Caf\\303\\251 Noir.keelpreset (2 bytes)', cpp)
            self.assertEqual(cmd_embed.read_file_list(root / "presets.files"), [str(folder / names[0]), str(folder / names[1])])

    def test_takes_several_lists_in_order(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            for name in ("a.bin", "b.bin", "c.bin"):
                (root / name).write_bytes(b"x")
            (root / "one.files").write_text(f"{root / 'b.bin'}\n", encoding="utf-8")
            (root / "two.files").write_text(f"{root / 'c.bin'}\n", encoding="utf-8")
            code, out = run_cli("embed", "several", str(root / "a.bin"), "--files-from", str(root / "one.files"),
                                "--files-from", str(root / "two.files"), "--out", str(root / "gen"))
            self.assertEqual(code, 0, out)
            cpp = (root / "gen" / "several.cpp").read_text(encoding="ascii")
            self.assertIn("return 3u;", cpp)
            for symbol in ('{"a.bin", k0_a,', '{"b.bin", k1_b,', '{"c.bin", k2_c,'):  # arguments, then each list in turn
                self.assertIn(symbol, cpp)

    def test_finishes_when_its_output_folder_is_outside_the_code_page(self):
        # Ninja pipes keel embed's output, so Python writes it in the ANSI code page. A build tree
        # under a name that page cannot spell (a Cyrillic account on a cp1252 system) made the last
        # print raise after the table was written, and every build failed. Run it the way a build
        # does: a pipe, and none of the settings this session's environment might add.
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "a.bin").write_bytes(b"x")
            out = root / "gen Ж中"
            environment = {k: v for k, v in os.environ.items() if k not in ("PYTHONIOENCODING", "PYTHONUTF8")}
            result = subprocess.run([sys.executable, str(HERE.parent / "keel.py"), "embed", "t", str(root / "a.bin"),
                                     "--out", str(out)], env=environment, capture_output=True)
            self.assertEqual(result.returncode, 0, result.stderr.decode("utf-8", "replace"))
            self.assertTrue((out / "t.cpp").exists())
            self.assertIn(b"embed: 1 file(s)", result.stdout)

    def test_escapes_a_name_for_a_cpp_string(self):
        self.assertEqual(cmd_embed.cpp_string_body('a "b" \\ c'), 'a \\"b\\" \\\\ c')
        self.assertEqual(cmd_embed.cpp_string_body("é1"), "\\303\\2511")  # a digit after an escape stays a digit
        self.assertEqual(cmd_embed.cpp_string_body("tab\there"), "tab\\011here")

    def test_refuses_an_empty_or_missing_list(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "empty.files").write_text("\n\n", encoding="utf-8")
            for listed, expected in (("empty.files", "no files given"), ("missing.files", "cannot read the file list")):
                errors = io.StringIO()
                with contextlib.redirect_stderr(errors):
                    code, out = run_cli("embed", "none", "--files-from", str(root / listed), "--out", str(root / "gen"))
                self.assertNotEqual(code, 0)
                self.assertIn(expected, errors.getvalue())
            self.assertFalse((root / "gen").exists())


class Scaffold(unittest.TestCase):
    def check_product(self, product: Path, expected_files):
        for relative in expected_files:
            path = product / relative
            self.assertTrue(path.exists(), relative)
            text = path.read_text(encoding="utf-8")
            self.assertIsNone(re.search(r"\{\{[A-Z_#/]+\}\}", text), relative)  # C++ brace-inits may hold "{{"

    def test_effect_without_editor(self):
        with tempfile.TemporaryDirectory() as tmp:
            code, out = run_cli("new", "DemoEffect", "--kind", "effect", "--dir", tmp)
            self.assertEqual(code, 0, out)
            product = Path(tmp) / "demo_effect"
            self.check_product(product, ["CMakeLists.txt", "README.md", "include/demo_effect/demo_effect.hpp",
                                         "src/demo_effect.cpp", "tests/demo_effect_test.cpp", "bench/demo_effect_bench.cpp"])
            cmake = (product / "CMakeLists.txt").read_text(encoding="utf-8")
            self.assertNotIn("EDITOR", cmake)
            self.assertIn('OUTPUT_NAME "Demo Effect"', cmake)
            self.assertIn("keel_register_render_model(keel::product_demo_effect", cmake)
            self.assertFalse((product / "src" / "demo_effect_editor.cpp").exists())
            self.assertFalse((product / "tests" / "demo_effect_editor_test.cpp").exists())
            self.assertIn('"com.example.demo-effect"', (product / "src" / "demo_effect.cpp").read_text(encoding="utf-8"))
            # A new product has nothing saved on an older ramp law: its first engine version ramps exactly.
            self.assertIn("spec.engine.exactRampsFrom = 1;", (product / "src" / "demo_effect.cpp").read_text(encoding="utf-8"))

    def test_instrument_with_editor(self):
        with tempfile.TemporaryDirectory() as tmp:
            code, out = run_cli("new", "DemoSynth", "--kind", "instrument", "--editor", "--vendor", "Acme Audio", "--dir", tmp)
            self.assertEqual(code, 0, out)
            product = Path(tmp) / "demo_synth"
            self.check_product(product, ["CMakeLists.txt", "include/demo_synth/demo_synth_editor.hpp", "src/demo_synth_editor.cpp",
                                         "tests/demo_synth_editor_test.cpp"])
            cmake = (product / "CMakeLists.txt").read_text(encoding="utf-8")
            self.assertIn("${DEMO_SYNTH_EDITOR_ARGS}", cmake)
            self.assertIn("DEPENDS keel::product_demo_synth ${DEMO_SYNTH_EDITOR_LIBS})", cmake)
            # The editor's own test: host automation reaches it with no publication in the product (ADR-0007).
            self.assertIn("keel_add_test(keel_demo_synth_editor_tests", cmake)
            editor_test = (product / "tests" / "demo_synth_editor_test.cpp").read_text(encoding="utf-8")
            self.assertIn("demo_synth_editor_shows_what_host_automation_set", editor_test)
            self.assertNotIn("publishSnapshot", editor_test)
            # Every visual system is the person's choice, standing on its scenery (docs/VISUAL_SYSTEM.md §16).
            editor = (product / "src" / "demo_synth_editor.cpp").read_text(encoding="utf-8")
            self.assertIn('appearance().offer(visualSystemChoices({"own", "Demo Synth", own}));', editor)
            self.assertIn("root.setGround(true);", editor)
            self.assertIn('header.emplace<AppearancePicker>(appearance(), "Style");', editor)
            source = (product / "src" / "demo_synth.cpp").read_text(encoding="utf-8")
            self.assertIn("spec.engine.exactRampsFrom = 1;", source)
            self.assertIn('"com.acme-audio.demo-synth"', source)
            self.assertIn('registerModel("acme-audio.DemoSynth"', source)
            self.assertIn("NotePortSpec", source)

    def test_external_project_is_the_same_product_around_find_package(self):
        with tempfile.TemporaryDirectory() as tmp:
            inside, outside = Path(tmp) / "inside", Path(tmp) / "outside"
            self.assertEqual(run_cli("new", "DemoOut", "--kind", "instrument", "--editor", "--dir", str(inside))[0], 0)
            code, out = run_cli("new", "DemoOut", "--kind", "instrument", "--editor", "--external", "--dir", str(outside))
            self.assertEqual(code, 0, out)
            product = outside / "demo_out"
            self.check_product(product, ["CMakeLists.txt", "README.md", "include/demo_out/demo_out.hpp",
                                         "src/demo_out.cpp", "src/demo_out_editor.cpp", "tests/demo_out_test.cpp",
                                         "presets/Init.keelpreset"])
            cmake = (product / "CMakeLists.txt").read_text(encoding="utf-8")
            self.assertIn("project(demo_out VERSION", cmake)
            # Not just the shape: the product pins the Keel that scaffolded it, whose version is
            # read here from the one place that declares it rather than from cmd_new, which would
            # only prove the scaffolder agrees with itself (docs/SDK.md, Compatibility).
            self.assertIn(f"find_package(Keel {keel_major_minor_from_header()} CONFIG REQUIRED)", cmake)
            self.assertLess(cmake.index("find_package(Keel"), cmake.index("keel_configure_project()"))
            self.assertLess(cmake.index("keel_configure_project()"), cmake.index("add_library(keel_product_demo_out"))
            # One product template: only the external project's setup and offline host differ.
            tree = (inside / "demo_out" / "CMakeLists.txt").read_text(encoding="utf-8")
            self.assertNotIn("find_package(Keel", tree)
            start = "add_library(keel_product_demo_out STATIC"
            host = "# Create the offline host after every model registration"
            self.assertEqual(cmake[cmake.index(start):cmake.index(host)].strip(), tree[tree.index(start):].strip())
            self.assertIn("keel_add_render_tool(keel_render_tool)", cmake[cmake.index(host):])
            self.assertNotIn("keel_add_render_tool", tree)
            for relative in ("src/demo_out.cpp", "include/demo_out/demo_out.hpp", "tests/demo_out_test.cpp"):
                self.assertEqual((product / relative).read_text(encoding="utf-8"),
                                 (inside / "demo_out" / relative).read_text(encoding="utf-8"), relative)
            readme = (product / "README.md").read_text(encoding="utf-8")
            self.assertIn("-DCMAKE_PREFIX_PATH", readme)
            self.assertNotIn("keel validate acme", readme)
            self.assertNotIn("<build>/products/", readme)

    def test_refuses_bad_names_and_existing_directories(self):
        with tempfile.TemporaryDirectory() as tmp:
            self.assertEqual(run_cli("new", "bad name", "--dir", tmp)[0], 1)
            self.assertEqual(run_cli("new", "Twice", "--dir", tmp)[0], 0)
            self.assertEqual(run_cli("new", "Twice", "--dir", tmp)[0], 1)
            self.assertEqual(run_cli("new", "Twice", "--dir", tmp, "--force")[0], 0)

    def test_preview_workflow_and_missing_cli_diagnostic(self):
        for kind in ("effect", "instrument"):
            with self.subTest(kind=kind), tempfile.TemporaryDirectory() as tmp:
                root = Path(tmp)
                self.assertEqual(run_cli("new", "DemoPreview", "--kind", kind, "--external", "--dir", tmp)[0], 0)
                product = root / "demo_preview"
                self.check_product(product, ["preview.py", "scenarios/preview.json"])
                compile((product / "preview.py").read_text(encoding="utf-8"), "preview.py", "exec")
                scene = json.loads((product / "scenarios/preview.json").read_text(encoding="utf-8"))
                self.assertEqual(scene["model"], "example.DemoPreview")
                self.assertTrue(scene["automation"])
                self.assertTrue(all(lane["param"].startswith("demo_preview.") for lane in scene["automation"]))
                self.assertEqual(bool(scene.get("notes")), kind == "instrument")
                output = root / "should not exist"
                result = subprocess.run([sys.executable, str(product / "preview.py"), "--keel",
                                         str(root / "missing.py"), "--out", str(output)],
                                        capture_output=True, text=True, timeout=10)
                self.assertEqual(result.returncode, 2, result.stdout + result.stderr)
                self.assertIn("installed SDK", result.stderr)
                self.assertFalse(output.exists())


class ProfileReport(unittest.TestCase):
    STATS = {"model": "keel.Gain", "sampleRate": 48000.0, "maxFrames": 512, "blockPlan": "fixed 512",
             "blocks": {"count": 100, "smallest": 512, "largest": 512, "meanMicros": 100.0, "worstMicros": 1066.7,
                        "worstIndex": 3, "p50Micros": 90.0, "p90Micros": 120.0, "p99Micros": 500.0},
             "rtViolations": 0, "allocations": 0, "zeroLengthCalls": 0, "aliased": False, "droppedAutomation": 0,
             "droppedEvents": 0, "peak": 0.5, "rms": 0.1, "dc": 0.0, "nonFiniteSamples": 0, "latency": 0, "tail": 0,
             "guardCompiledIn": True}

    def test_budget_percentages(self):
        text = cmd_profile.report(self.STATS)
        self.assertIn("worst block 10.0 %", text)
        self.assertIn("mean 0.9 %", text)
        self.assertIn("peak -6.0 dBFS", text)
        self.assertIn("0 violations, 0 allocations", text)

    def test_marks_an_underpowered_p99(self):
        # Below 299 blocks the times are not even 95 % likely to include one above the true p99, and
        # keel-render's p99 is the worst block up to 99. The default profile has 188 blocks.
        import math
        self.assertEqual(cmd_profile.P99_TAIL_BLOCKS, math.ceil(math.log(0.05) / math.log(0.99)))
        text = cmd_profile.report(self.STATS)  # 100 blocks
        self.assertIn("p99 0.500*   worst", text)
        self.assertIn("* p99 from 100 blocks, fewer than 299: too few to be 95 % likely to contain a block above "
                      "the true 99th percentile\n", text)
        default = json.loads(json.dumps(self.STATS))
        default["blocks"]["count"] = 94  # one second at 512 frames
        self.assertIn("below 100 blocks it is the worst block", cmd_profile.report(default))
        enough = json.loads(json.dumps(self.STATS))
        enough["blocks"]["count"] = 299
        text = cmd_profile.report(enough)
        self.assertIn("p99 0.500   worst", text)
        self.assertNotIn("*", text)

    def test_generated_scenarios_carry_the_parameter_ids(self):
        # keel-render refuses a scenario naming an id its hosted table lacks, which is how a binary
        # linked before a model change is caught; the ids come from the description profile already
        # asks the tool for, so every generated scenario carries them.
        from keelcli import scenarios
        args = mock.Mock(scenario=None, kind="auto", sample_rate=48000, block=512, random_blocks=False,
                         layout="stereo", seconds=0.1, voices=8)
        info = {"audioInputs": 1, "notePorts": 0, "parameters": [{"id": "gain.gain"}, {"id": "gain.mute"}]}
        with tempfile.TemporaryDirectory() as tmp:
            path = scenarios.generate(args, "keel.Gain", info, Path(tmp))
            scene = json.loads(path.read_text(encoding="utf-8"))
        self.assertEqual(scene["parameters"], ["gain.gain", "gain.mute"])
        self.assertEqual(scene["inputs"], {"main": "input.wav"})
        self.assertNotIn("notes", scene)


class Bench(unittest.TestCase):
    def test_finds_every_bench_executable_whatever_its_prefix(self):
        # A product names its benchmark by its own target (High Wired Nerves: highwirednerves_engine_bench),
        # which the old keel_* glob never saw.
        from keelcli.common import find_benches
        with tempfile.TemporaryDirectory() as tmp:
            build = Path(tmp)
            for rel in (f"Release/keel_rt_bench{EXE}", f"examples/Release/keel_tape_delay_bench{EXE}",
                        f"products/highwirednerves/Release/highwirednerves_engine_bench{EXE}",
                        f"Release/keel_rt_tests{EXE}", f"Guarded/keel_rt_bench{EXE}"):
                (build / rel).parent.mkdir(parents=True, exist_ok=True)
                (build / rel).write_bytes(b"")
            names = [b.name for b in find_benches(build, "Release")]
        self.assertEqual(names, [f"keel_rt_bench{EXE}", f"keel_tape_delay_bench{EXE}", f"highwirednerves_engine_bench{EXE}"])

    def test_default_baseline_follows_the_run_s_compiler(self):
        from keelcli import cmd_bench
        from keelcli.common import CliError
        with tempfile.TemporaryDirectory() as tmp:
            directory = Path(tmp)
            for name in ("box-msvc-release.json", "box-clang-release.json", "box-msvc-guarded.json"):
                (directory / name).write_text("{}", encoding="utf-8")
            self.assertEqual(cmd_bench.default_baseline("Release", "clang", directory).name, "box-clang-release.json")
            self.assertEqual(cmd_bench.default_baseline("Release", "MSVC", directory).name, "box-msvc-release.json")
            self.assertEqual(cmd_bench.default_baseline("Guarded", "", directory).name, "box-msvc-guarded.json")
            self.assertEqual(cmd_bench.default_baseline("Guarded", "clang", directory).name, "box-msvc-guarded.json")
            with self.assertRaises(CliError):
                cmd_bench.default_baseline("Release", "", directory)  # two files and no compiler to choose by


class DocsSite(unittest.TestCase):
    def test_renders_every_page_with_rewritten_links(self):
        with tempfile.TemporaryDirectory() as tmp:
            pages = cmd_docs.render_site(Path(tmp))
            self.assertGreater(len(pages), 10)
            index = Path(tmp) / "index.html"
            self.assertTrue(index.exists())
            self.assertTrue((Path(tmp) / "docs" / "ARCHITECTURE.html").exists())
            text = index.read_text(encoding="utf-8")
            self.assertIn('href="docs/ARCHITECTURE.html"', text)
            self.assertNotIn('href="docs/ARCHITECTURE.md"', text)


class BuiltTools(unittest.TestCase):
    """Commands over keel-render; skipped when the tool is not built."""

    def setUp(self):
        class Args:
            build_dir = os.environ.get("KEEL_BUILD_DIR")
            config = os.environ.get("KEEL_CONFIG")
        self.args = Args()
        self.render = tool(build_dir(self.args), config_of(self.args, "Release"), "tools", "keel-render")
        if not self.render.exists():
            self.skipTest(f"keel-render not built at {self.render}")

    def cli(self, *argv):
        extra = ["--build-dir", str(build_dir(self.args)), "--config", config_of(self.args, "Release")]
        return run_cli(*argv, *extra)

    def test_params_list_and_export(self):
        code, out = self.cli("params", "list")
        self.assertEqual(code, 0)
        code, out = self.cli("params", "export", "keel.Gain", "--format", "json")
        self.assertEqual(code, 0)
        info = json.loads(out)
        self.assertEqual(info["model"], "keel.Gain")
        self.assertIn("parameters", info)
        self.assertIn("audioInputs", info)
        code, out = self.cli("params", "export", "keel.Gain", "--format", "schema")
        schema = json.loads(out)
        self.assertEqual(schema["type"], "object")
        self.assertIn("parameters", schema["properties"])

    def test_profile_and_trace_on_a_builtin_model(self):
        code, out = self.cli("profile", "keel.Echo", "--seconds", "0.5")
        self.assertEqual(code, 0, out)
        self.assertIn("block time", out)
        if config_of(self.args, "Release") == "Guarded":
            code, out = self.cli("trace", "keel.Echo", "--seconds", "0.25")
            self.assertEqual(code, 0, out)

    def test_validation_evidence_from_real_renderer(self):
        with tempfile.TemporaryDirectory(prefix="keel evidence 雪 ") as tmp:
            destination = Path(tmp) / "report"
            code, out = self.cli("validate", "keel.Gain", "--no-clap", "--no-vst3", "--cycles", "5", "--report", str(destination))
            self.assertEqual(code, 0, out)
            report = json.loads((destination / "report.json").read_text(encoding="utf-8"))
            self.assertEqual(report["status"], "partial")
            self.assertEqual(report["counts"], {"pass": 1, "fail": 0, "skip": 2})
            self.assertEqual(report["subject"]["identity"]["model"], "keel.Gain")
            self.assertEqual(report["provenance"]["sdkVersion"], "0.1.0")
            lifecycle = next(s for s in report["steps"] if s["kind"] == "simulated-host")
            log = (destination / lifecycle["log"]).read_text(encoding="utf-8")
            self.assertIn("5 reconfigure/reset/deactivate/reactivate cycles", log)
            self.assertIn("PASS: 0 failure(s)", log)
            self.assertEqual(len(report["provenance"]["artifacts"][0]["files"][0]["sha256"]), 64)

    def test_setup_program_installs_and_uninstalls_the_product(self):
        build, config = build_dir(self.args), config_of(self.args, "Release")
        if os.name != "nt" or not tool(build, config, "tools", "keel-pack").exists():
            self.skipTest("the installer's programs are not built")
        app = build / "apps" / config / f"keel-reference-chain{EXE}"
        if not (build / "plugins" / config / "Keel Reference Chain.clap").exists() or not app.exists():
            self.skipTest("Keel Reference Chain is not built")
        described = subprocess.run([str(self.render), "--params", "keel.ReferenceChain", "--json"], capture_output=True, text=True)
        identity = json.loads(described.stdout)
        from keelcli import signing
        with tempfile.TemporaryDirectory(prefix="keel setup 雪 ") as tmp:
            folder = Path(tmp)
            options, thumbprint = [], None
            if signing.find_signtool() is not None and openssl_program() is not None:
                pfx, thumbprint = throwaway_certificate(folder)
                usable, why = signtool_can_use_a_certificate_file(folder, pfx, app)
                if usable:
                    options = ["--pfx", str(pfx), "--allow-untrusted-root"]
                else:
                    # The installer is still built, installed and removed; only its signing is left out.
                    print(f"\n  signing left out: signtool cannot use a certificate file in this account: {why}",
                          file=sys.stderr)
                    thumbprint = None
            with mock.patch.dict(os.environ, {"KEEL_SIGN_PFX_PASSWORD": ""}):
                code, out = self.cli("package", "Keel Reference Chain", "--app", "keel-reference-chain", "--installer",
                                     "--out", str(folder / "dist"), *options)
            self.assertEqual(code, 0, out)
            setups = list((folder / "dist").glob("*-setup.exe"))
            self.assertEqual(len(setups), 1, out)
            self.assertIn(f"-{identity['version']}-", setups[0].name)
            root = folder / "root"
            self.assertEqual(subprocess.run([str(setups[0]), "/quiet", f"/root={root}"]).returncode, 0)
            product = root / "Program Files" / identity["vendor"] / identity["name"]
            vst3 = root / "Common Files" / "VST3" / "Keel Reference Chain.vst3"
            clap = root / "Common Files" / "CLAP" / "Keel Reference Chain.clap"
            uninstaller = product / f"Uninstall {identity['name']}.exe"
            for path in (vst3 / "Contents" / "x86_64-win" / "Keel Reference Chain.vst3", clap, product / app.name, uninstaller):
                self.assertTrue(path.is_file(), path)
            self.assertFalse([p for p in root.rglob("*") if p.suffix.lower() in (".pdb", ".ilk")], "debug files were installed")
            if (build / "apps" / config / "keel-reference-chain.pdb").exists():
                symbols = list((folder / "dist").glob("*-symbols.zip"))
                self.assertEqual(len(symbols), 1, out)
                with zipfile.ZipFile(symbols[0]) as archive:
                    names = archive.namelist()
                pattern = r"keel-reference-chain\.pdb/[0-9A-F]{33,}/keel-reference-chain\.pdb"
                self.assertTrue(any(re.fullmatch(pattern, name) for name in names), names)
            self.assertIn(f"product {identity['id']}\n", (product / "install-record.txt").read_text(encoding="utf-8"))
            if thumbprint:
                # The payload is found in front of the signature, and what it installs is signed too.
                code, out = run_cli("sign", "--verify", "--allow-untrusted-root", "--thumbprint", thumbprint,
                                    str(setups[0]), str(uninstaller), str(vst3), str(clap), str(product / app.name))
                self.assertEqual(code, 0, out)
            copy = folder / "uninstall.exe"
            shutil.copyfile(uninstaller, copy)
            self.assertEqual(subprocess.run([str(copy), "/quiet", f"/root={root}", f"/from={product}"]).returncode, 0)
            for path in (vst3, clap, product):
                self.assertFalse(path.exists(), path)


@unittest.skipUnless(os.name == "nt", "Authenticode signing is Windows'")
class Signing(unittest.TestCase):
    """keel sign with a throwaway certificate file; skipped without signtool, OpenSSL or the built stub."""

    def setUp(self):
        from keelcli import signing

        class Args:
            build_dir = os.environ.get("KEEL_BUILD_DIR")
            config = os.environ.get("KEEL_CONFIG")
        self.program = tool(build_dir(Args()), config_of(Args(), "Release"), "tools", "keel-installer-stub")
        if not self.program.exists():
            self.skipTest(f"keel-installer-stub not built at {self.program}")
        if signing.find_signtool() is None or openssl_program() is None:
            self.skipTest("signtool or OpenSSL is not installed")

    def test_signs_verifies_and_notices_a_changed_file(self):
        with tempfile.TemporaryDirectory(prefix="keel sign 雪 ") as tmp:
            folder = Path(tmp)
            pfx, thumbprint = throwaway_certificate(folder)
            usable, why = signtool_can_use_a_certificate_file(folder, pfx, self.program)
            if not usable:
                self.skipTest(f"signtool cannot use a certificate file in this Windows account: {why}")
            program = folder / "program.exe"
            shutil.copyfile(self.program, program)
            with mock.patch.dict(os.environ, {"KEEL_SIGN_PFX_PASSWORD": ""}):
                code, out = run_cli("sign", str(program), "--pfx", str(pfx), "--allow-untrusted-root", "--description", "Keel test")
            self.assertEqual(code, 0, out)
            self.assertIn(thumbprint, out)
            code, out = run_cli("sign", "--verify", str(program), "--allow-untrusted-root", "--thumbprint", thumbprint)
            self.assertEqual(code, 0, out)
            # An untrusted root fails unless accepted; another signer fails even then.
            self.assertEqual(run_cli("sign", "--verify", str(program))[0], 1)
            self.assertEqual(run_cli("sign", "--verify", str(program), "--allow-untrusted-root", "--thumbprint", "0" * 40)[0], 1)
            changed = folder / "changed.exe"
            data = bytearray(program.read_bytes())
            data[len(data) // 2] ^= 0xFF
            changed.write_bytes(bytes(data))
            code, out = run_cli("sign", "--verify", str(changed), "--allow-untrusted-root")
            self.assertEqual(code, 1)
            self.assertIn("changed after it was signed", out)
            unsigned = folder / "unsigned.exe"
            shutil.copyfile(self.program, unsigned)
            code, out = run_cli("sign", "--verify", str(unsigned), "--allow-untrusted-root")
            self.assertEqual(code, 1)
            self.assertIn("not signed", out)


if __name__ == "__main__":
    unittest.main()
