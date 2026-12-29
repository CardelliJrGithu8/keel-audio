"""Fault checks for source identity, crop recipes and optimized-Python validation bypass."""
from __future__ import annotations

import copy
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

from generate_material_catalog import emit, read_catalog

ROOT = Path(__file__).resolve().parents[1]
KIT = ROOT / "assets/visual-kit/v2"


class CatalogTests(unittest.TestCase):
    def test_kit04_catalog_and_stable_identities_are_exact(self):
        kit = ROOT / "assets/visual-kit/v4"
        assets = read_catalog(kit / "manifest.json")
        self.assertEqual([(a["id"], a["role"]) for a in assets], [
            ("jade", "knob"), ("ruby", "knob"), ("nocturne", "panel"), ("chalk", "panel")])
        self.assertEqual((kit / "catalog.hpp").read_text(), emit(assets, "materialKit04"))

    def test_kit04_refuses_role_reordering_and_foreign_namespace(self):
        document = json.loads((ROOT / "assets/visual-kit/v4/manifest.json").read_text())
        for change in ("order", "namespace"):
            altered = copy.deepcopy(document)
            if change == "order":
                altered["assets"][0], altered["assets"][1] = altered["assets"][1], altered["assets"][0]
            else:
                altered["namespace"] = "materialKit03"
            with tempfile.TemporaryDirectory(prefix="keel-material-kit04-") as tmp:
                manifest = Path(tmp) / "manifest.json"
                manifest.write_text(json.dumps(altered))
                with self.assertRaises(AssertionError):
                    read_catalog(manifest)

    def test_kit03_catalog_and_namespace_are_exact(self):
        kit = ROOT / "assets/visual-kit/v3"
        self.assertEqual((kit / "catalog.hpp").read_text(),
                         emit(read_catalog(kit / "manifest.json"), "materialKit03"))

    def test_kit_namespace_cannot_inject_source_or_select_another_kit(self):
        document = json.loads((ROOT / "assets/visual-kit/v3/manifest.json").read_text())
        for namespace in ("materialKit02", "injected {", "unknown"):
            document["namespace"] = namespace
            with tempfile.TemporaryDirectory(prefix="keel-material-namespace-") as tmp:
                manifest = Path(tmp) / "manifest.json"
                manifest.write_text(json.dumps(document))
                with self.assertRaises(AssertionError):
                    read_catalog(manifest)

    def test_unknown_kit_and_emit_namespace_are_refused(self):
        document = json.loads((KIT / "manifest.json").read_text())
        document["kit"] = "material-kit-future"
        with tempfile.TemporaryDirectory(prefix="keel-material-unknown-") as tmp:
            manifest = Path(tmp) / "manifest.json"
            manifest.write_text(json.dumps(document))
            with self.assertRaises(AssertionError):
                read_catalog(manifest)
        with self.assertRaises(AssertionError):
            emit([], "injected {")

    def test_retained_catalog_is_exactly_the_validated_recipe_output(self):
        self.assertEqual((KIT / "catalog.hpp").read_text(), emit(read_catalog(KIT / "manifest.json")))

    def test_replacing_png_bytes_is_rejected_before_recipe_output(self):
        document = json.loads((KIT / "manifest.json").read_text())
        with tempfile.TemporaryDirectory(prefix="keel-material-corruption-") as tmp:
            folder = Path(tmp)
            manifest = folder / "manifest.json"
            manifest.write_text(json.dumps(document))
            asset = document["assets"][0]["file"]
            payload = bytearray((KIT / asset).read_bytes())
            payload[-1] ^= 1
            (folder / asset).write_bytes(payload)
            with self.assertRaises(AssertionError):
                read_catalog(manifest)

    def test_path_traversal_is_rejected_before_file_access(self):
        document = json.loads((KIT / "manifest.json").read_text())
        document["assets"][0]["file"] = "../outside.png"
        with tempfile.TemporaryDirectory(prefix="keel-material-path-") as tmp:
            manifest = Path(tmp) / "manifest.json"
            manifest.write_text(json.dumps(document))
            with self.assertRaises(AssertionError):
                read_catalog(manifest)

    def test_role_and_identity_reordering_is_rejected(self):
        document = json.loads((KIT / "manifest.json").read_text())
        document["assets"][0], document["assets"][1] = document["assets"][1], document["assets"][0]
        with tempfile.TemporaryDirectory(prefix="keel-material-order-") as tmp:
            manifest = Path(tmp) / "manifest.json"
            manifest.write_text(json.dumps(document))
            with self.assertRaises(AssertionError):
                read_catalog(manifest)

    def test_crop_crossing_source_boundary_is_rejected(self):
        document = copy.deepcopy(json.loads((KIT / "manifest.json").read_text()))
        document["assets"][0]["crop_pixels"] = [1254, 0, 1, 1]
        with tempfile.TemporaryDirectory(prefix="keel-material-crop-") as tmp:
            folder = Path(tmp)
            first = document["assets"][0]["file"]
            (folder / first).write_bytes((KIT / first).read_bytes())
            manifest = folder / "manifest.json"
            manifest.write_text(json.dumps(document))
            with self.assertRaises(AssertionError):
                read_catalog(manifest)

    def test_optimized_python_refuses_instead_of_skipping_guards(self):
        with tempfile.TemporaryDirectory(prefix="keel-material-optimize-") as tmp:
            output = Path(tmp) / "unsafe.hpp"
            result = subprocess.run([sys.executable, "-O", str(ROOT / "scripts/generate_material_catalog.py"),
                "--manifest", str(KIT / "manifest.json"), "--out", str(output)], capture_output=True, text=True)
            self.assertNotEqual(result.returncode, 0)
            self.assertIn("without -O", result.stderr)
            self.assertFalse(output.exists())


if __name__ == "__main__":
    unittest.main()
