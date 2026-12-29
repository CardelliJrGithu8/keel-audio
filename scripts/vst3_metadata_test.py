"""Exercise the metadata host against a real fixture DLL, independently parsing its strict JSON."""
import argparse
import json
import os
from pathlib import Path
import subprocess
import tempfile
import unittest


def class_id(identity: str) -> str:
    """Keel's frozen four-word identity contract, checked against the factory's COM UID text."""
    words = []
    for seed in (0x811C9DC5, 0x9E3779B9, 0x7F4A7C15, 0x2545F491):
        word = seed
        for byte in identity.encode("utf-8"):
            word = ((word ^ byte) * 16777619) & 0xFFFFFFFF
        words.append(f"{word:08X}")
    return "".join(words)


class Metadata(unittest.TestCase):
    def command(self, *args):
        return subprocess.run([str(OPTIONS.tool), *map(str, args)], capture_output=True, text=True, timeout=30)

    def test_factory_identity_unicode_escaping_and_abi_truncation(self):
        data = json.loads(OPTIONS.manifest.read_text(encoding="utf-8"))
        self.assertEqual(data["Name"], "Keel Metadata Ω")
        self.assertEqual(data["Version"], "3.2.17")
        self.assertEqual(data["Factory Info"], {
            "Vendor": 'Écho "Lab" \\ 🛰', "URL": 'https://example.invalid/path?q="quoted"&x=\\value',
            "E-Mail": "", "Flags": {"Unicode": True, "Classes Discardable": False, "Component Non Discardable": False}})
        self.assertEqual(len(data["Classes"]), 1)
        product = data["Classes"][0]
        name = 'Keel "雪" \\\n🎛 012345678901234567890123456789012345678901234567890123456789'
        # PClassInfoW has 64 UTF-16 code units including the terminator. Never split a surrogate.
        expected = ""
        for char in name:
            if len((expected + char).encode("utf-16-le")) > 126:
                break
            expected += char
        self.assertEqual(product["Name"], expected)
        self.assertNotEqual(product["Name"], name)
        self.assertEqual(product["Vendor"], 'Écho "Lab" \\ 🛰')
        self.assertEqual(product["CID"], class_id("com.keel.metadata-fixture"))
        self.assertEqual(product["Category"], "Audio Module Class")
        self.assertEqual(product["Sub Categories"], ["Instrument", "Synth"])
        self.assertEqual(product["Class Flags"], 0)
        self.assertEqual(product["Cardinality"], 2147483647)
        self.assertEqual(product["Version"], data["Version"])
        self.assertRegex(product["SDKVersion"], r"^VST 3\.")
        self.assertEqual(product["Snapshots"], [])
        self.assertNotIn("Compatibility", data)
        result = self.command("--check", OPTIONS.binary, OPTIONS.manifest)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_check_rejects_stale_or_missing_metadata_without_writing(self):
        with tempfile.TemporaryDirectory(prefix="keel module metadata 雪 ") as tmp:
            path = Path(tmp) / "moduleinfo.json"
            result = self.command("--check", OPTIONS.binary, path)
            self.assertEqual(result.returncode, 1)
            self.assertFalse(path.exists())
            path.write_text('{"Name":"old"}', encoding="utf-8")
            result = self.command("--check", OPTIONS.binary, path)
            self.assertEqual(result.returncode, 1)
            self.assertIn("missing or stale", result.stderr)
            self.assertEqual(path.read_text(encoding="utf-8"), '{"Name":"old"}')
            result = self.command(OPTIONS.binary, path)
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(path.read_bytes(), OPTIONS.manifest.read_bytes())
            self.assertFalse(path.with_suffix(".json.tmp").exists())
            os.utime(path, ns=(1_700_000_000_000_000_000, 1_700_000_000_000_000_000))
            modified = path.stat().st_mtime_ns
            result = self.command(OPTIONS.binary, path)
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(path.stat().st_mtime_ns, modified)

    def test_failures_preserve_existing_output(self):
        with tempfile.TemporaryDirectory(prefix="keel-module-failure-") as tmp:
            path = Path(tmp) / "moduleinfo.json"
            path.write_bytes(b"existing output")
            result = self.command(Path(tmp) / "missing.vst3", path)
            self.assertEqual(result.returncode, 1)
            self.assertEqual(path.read_bytes(), b"existing output")
            result = self.command(OPTIONS.binary, Path(tmp) / "missing-directory" / "moduleinfo.json")
            self.assertEqual(result.returncode, 1)
            self.assertIn("cannot write", result.stderr)


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--tool", type=Path, required=True)
    parser.add_argument("--binary", type=Path, required=True)
    parser.add_argument("--manifest", type=Path, required=True)
    OPTIONS = parser.parse_args()
    unittest.main(argv=[__file__], verbosity=2)
