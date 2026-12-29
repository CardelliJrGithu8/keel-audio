#!/usr/bin/env python3
"""Offline material-kit preflight; estimates only, without image decoding or native rendering.

Paths are relative to this worktree, even when invoked from another directory. Crops never
reduce registered-image storage. A successful result is not a renderer packing/residency test.
Exit 0: validated inputs within configured budgets; 1: exceeded budget; 2: invalid input.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import math
from pathlib import Path
import re
import struct
import sys

from generate_material_catalog import read_catalog


ROOT = Path(__file__).resolve().parents[1]
ID = re.compile(r"[a-z][a-z0-9-]*\Z")
SYSTEMS = {"luxury", "laboratory", "classic"}
CONTROL_TYPES = {"Knob", "Slider", "Toggle", "Button", "Label", "Meter"}


def bounded_number(low: float, high: float):
    def parse(value: str) -> float:
        try:
            result = float(value)
        except ValueError as error:
            raise argparse.ArgumentTypeError("expected a number") from error
        if not math.isfinite(result) or not low <= result <= high:
            raise argparse.ArgumentTypeError(f"expected a finite number in {low}..{high}")
        return result

    return parse


def bounded_integer(low: int, high: int):
    def parse(value: str) -> int:
        try:
            result = int(value)
        except ValueError as error:
            raise argparse.ArgumentTypeError("expected an integer") from error
        if not low <= result <= high:
            raise argparse.ArgumentTypeError(f"expected an integer in {low}..{high}")
        return result

    return parse


def local_path(value: str | Path, *, suffix: str | None = None) -> Path:
    path = Path(value)
    # Reject lexical traversal even when normalization would happen to remain inside ROOT.
    if ".." in path.parts:
        raise ValueError(f"path traversal refused: {value}")
    result = (path if path.is_absolute() else ROOT / path).resolve()
    if not result.is_relative_to(ROOT):
        raise ValueError(f"path outside this worktree refused: {value}")
    if suffix and result.suffix.lower() != suffix:
        raise ValueError(f"expected a {suffix} path: {value}")
    return result


def reject_constant(value: str):
    raise ValueError(f"nonfinite JSON number refused: {value}")


def unique_object(pairs):
    result = {}
    for key, value in pairs:
        if key in result:
            raise ValueError(f"duplicate JSON member: {key}")
        result[key] = value
    return result


def read_json(path: Path):
    if path.stat().st_size > 1024 * 1024:
        raise ValueError("JSON input exceeds 1 MiB")
    result = json.loads(path.read_text(encoding="utf-8"), parse_constant=reject_constant,
                        object_pairs_hook=unique_object)
    if not isinstance(result, dict):
        raise ValueError("JSON input must be an object")
    return result


def rect(value, canvas):
    if not isinstance(value, list) or len(value) != 4:
        raise ValueError("recipe rectangle requires [x,y,width,height]")
    if any(type(v) not in (int, float) or not math.isfinite(v) for v in value):
        raise ValueError("recipe rectangle requires finite numeric coordinates")
    x, y, width, height = value
    if x < 0 or y < 0 or width <= 0 or height <= 0 or x + width > canvas[0] or y + height > canvas[1]:
        raise ValueError("recipe rectangle lies outside its canvas")


def validate_recipes(document, assets):
    if document.get("schema") != 1 or document.get("kit") not in {"material-kit-03", "material-kit-04"}:
        raise ValueError("unsupported recipe schema or kit")
    recipes = document.get("recipes")
    if not isinstance(recipes, list) or not 1 <= len(recipes) <= 64:
        raise ValueError("expected 1..64 recipes")
    by_id = {asset["id"]: asset for asset in assets}
    seen = set()
    for recipe in recipes:
        identity = recipe["id"]
        if not isinstance(identity, str) or not ID.fullmatch(identity) or identity in seen:
            raise ValueError("invalid or duplicate recipe id")
        seen.add(identity)
        if recipe["system"] not in SYSTEMS:
            raise ValueError("recipe system must name an existing selected visual system")
        canvas = recipe["canvas_dip"]
        if (not isinstance(canvas, list) or len(canvas) != 2 or
                any(type(v) not in (int, float) or not math.isfinite(v) or not 128 <= v <= 4096 for v in canvas)):
            raise ValueError("recipe canvas dimensions must be finite and in 128..4096 DIP")
        panel = recipe["panel"]
        if by_id[panel["asset"]]["role"] != "panel" or panel["look"] != "artwork::PanelLook":
            raise ValueError("recipe panel must use an existing panel asset and public look")
        rect(panel["rect_dip"], canvas)
        opacity = panel["opacity"]
        if type(opacity) not in (int, float) or not math.isfinite(opacity) or not 0 <= opacity <= 1:
            raise ValueError("panel opacity must be in 0..1")
        regions = recipe["reserved_regions"]
        controls = recipe["controls"]
        if not isinstance(regions, list) or not isinstance(controls, list) or not 1 <= len(regions) <= 32 or not 1 <= len(controls) <= 128:
            raise ValueError("recipe region/control counts exceed planning limits")
        for region in regions:
            if region["kind"] not in {"header", "opaque-text-surface"}:
                raise ValueError("unknown recipe region kind")
            rect(region["rect_dip"], canvas)
        control_ids = set()
        for control in controls:
            identity = control["id"]
            if not isinstance(identity, str) or not ID.fullmatch(identity) or identity in control_ids:
                raise ValueError("invalid or duplicate control id")
            control_ids.add(identity)
            if control["type"] not in CONTROL_TYPES or control["state_source"] != "native":
                raise ValueError("controls must use supported public native widgets and state")
            rect(control["rect_dip"], canvas)
            if control["type"] == "Meter":
                levels = control["specimen_levels_linear"]
                if (not isinstance(levels, list) or not 1 <= len(levels) <= 16 or
                        any(type(v) not in (int, float) or not math.isfinite(v) or not 0 <= v <= 1 for v in levels)):
                    raise ValueError("meters require 1..16 finite specimen amplitudes in 0..1")
            if "asset" in control:
                if control["type"] == "Button":
                    if control.get("look") != "artwork::ButtonLook" or by_id[control["asset"]]["role"] != "panel":
                        raise ValueError("material buttons require a panel texture and ButtonLook")
                    continue
                if (control["type"] != "Knob" or control.get("look") != "artwork::KnobLook" or
                        by_id[control["asset"]]["role"] != "knob"):
                    raise ValueError("only native knobs use the recipe's knob artwork")
                face = control["knob_face_dip"]
                body = control["body_ratio"]
                if type(face) not in (int, float) or not math.isfinite(face) or not 8 <= face <= 4096:
                    raise ValueError("knob face must match Knob::setDiameter's minimum of 8 DIP")
                if type(body) not in (int, float) or not math.isfinite(body) or not 0.35 <= body <= 0.85:
                    raise ValueError("recipe body ratio lies outside KnobStyle's clamp range")
                if control["rect_dip"][2] < face + 16 or control["rect_dip"][3] < face + 32:
                    raise ValueError("knob plan must reserve face plus native caption space")
    return recipes


def make_report(args):
    manifest = local_path(args.manifest, suffix=".json")
    recipes_path = local_path(args.recipes, suffix=".json")
    output = local_path(args.output, suffix=".json")
    source = read_json(manifest)
    if source.get("kit") != f"material-kit-{args.kit}" or source.get("namespace") != f"materialKit{args.kit}":
        raise ValueError("manifest differs from the explicitly selected material kit")
    protected = {manifest, recipes_path}
    # Inspect every path before read_catalog opens any referenced original.
    for asset in source["assets"]:
        filename = asset["file"]
        if not isinstance(filename, str) or not re.fullmatch(r"[a-z][a-z0-9-]*\.png", filename):
            raise ValueError("asset filename must be a simple PNG basename")
        protected.add(local_path(manifest.parent / filename, suffix=".png"))
    if output in protected:
        raise ValueError("report may not overwrite an input")
    if output.exists() and read_json(output).get("report") != "design-asset-budget":
        raise ValueError("refusing to overwrite a file that is not a budget report")
    assets = read_catalog(manifest)
    recipe_document = read_json(recipes_path)
    if recipe_document.get("kit") != source["kit"]:
        raise ValueError("recipe and manifest kits differ")
    recipes = validate_recipes(recipe_document, assets)
    limits = []
    warnings = []
    rows = []
    resolution = []
    for asset in assets:
        width, height = asset["pixels"]
        if max(width, height) > args.max_original_side:
            limits.append(f"{asset['id']}: original exceeds max-original-side")
        if args.runtime_side > max(width, height):
            raise ValueError(f"{asset['id']}: runtime-side would enlarge the original")
        # Exact ratio/floor estimate matching the square v3 preparation, never a crop allocation.
        prepared = [max(1, width * args.runtime_side // max(width, height)),
                    max(1, height * args.runtime_side // max(width, height))]
        if max(prepared) > args.max_registered_side or max(prepared) > args.atlas_side:
            limits.append(f"{asset['id']}: full registered image exceeds a configured side limit")
        crop = asset["crop_normalized"]
        effective = [prepared[0] * crop[2], prepared[1] * crop[3]]
        rows.append({"id": asset["id"], "role": asset["role"], "file": asset["file"],
                     "source_sha256": asset["sha256"], "source_pixels": [width, height],
                     "source_crop_pixels": asset["crop_pixels"],
                     "source_png_bytes": (manifest.parent / asset["file"]).stat().st_size,
                     "decoded_rgba_bytes": width * height * 4,
                     "prepared_pixels": prepared, "prepared_rgba_bytes": math.prod(prepared) * 4,
                     "crop_normalized": crop, "effective_prepared_crop_pixels": effective})
        if asset["role"] == "knob":
            for dip in args.knob_dips:
                for scale in args.scales:
                    needed = dip * scale / 100 * args.body_ratio
                    sufficient = min(effective) >= needed
                    resolution.append({"asset": asset["id"], "face_dip": dip, "scale_percent": scale,
                                       "body_device_pixels": needed, "effective_crop_pixels": effective,
                                       "crop_pixels_per_body_pixel": min(effective) / needed,
                                       "meets_sample_count_estimate": sufficient})
                    if not sufficient:
                        warnings.append(f"{asset['id']}: crop sample count below body at {dip:g} DIP / {scale:g}%")
    prepared_bytes = sum(row["prepared_rgba_bytes"] for row in rows)
    decoded_bytes = sum(row["decoded_rgba_bytes"] for row in rows)
    area = sum(math.prod(row["prepared_pixels"]) for row in rows)
    if len(rows) > args.max_assets:
        limits.append("asset count exceeds max-assets")
    if area > args.atlas_side ** 2:
        limits.append("sum of full image areas exceeds one atlas area")
    if prepared_bytes > args.max_prepared_bytes:
        limits.append("prepared RGBA storage exceeds max-prepared-bytes")
    if decoded_bytes > args.max_decoded_bytes:
        limits.append("all-originals decoded RGBA storage exceeds max-decoded-bytes")
    report = {
        "schema": 1, "report": "design-asset-budget", "kit": source["kit"],
        "inputs": {"manifest": manifest.relative_to(ROOT).as_posix(),
                   "manifest_sha256": hashlib.sha256(manifest.read_bytes()).hexdigest(),
                   "recipes": recipes_path.relative_to(ROOT).as_posix(),
                   "recipes_sha256": hashlib.sha256(recipes_path.read_bytes()).hexdigest()},
        "configuration": {key: getattr(args, key) for key in (
            "runtime_side", "body_ratio", "knob_dips", "scales", "max_original_side",
            "max_registered_side", "atlas_side", "max_assets", "max_prepared_bytes", "max_decoded_bytes")},
        "preparation": "Control-thread estimate: decode full original to RGBA8, downsample full image; crop is draw metadata only. No images decoded or registered by this tool.",
        "runtime_side_matches_manifest": all(a["runtime_side"] == args.runtime_side for a in assets),
        "assets": rows, "knob_resolution_estimates": resolution,
        "totals": {"asset_count": len(rows), "source_png_bytes": sum(r["source_png_bytes"] for r in rows),
                   "all_originals_decoded_rgba_bytes": decoded_bytes,
                   "prepared_rgba_bytes": prepared_bytes,
                   "originals_plus_prepared_rgba_bytes": decoded_bytes + prepared_bytes,
                   "combined_bytes_note": "If all originals and prepared copies coexist; not a measured peak. Decoder temporaries, object overhead and GPU copies excluded."},
        "single_atlas_estimate": {"side": args.atlas_side, "capacity_texels": args.atlas_side ** 2,
                                  "assumption": "Each manifest asset is prepared and registered once; controls reuse its ImageId. Other scene images are excluded.",
                                  "capacity_rgba_bytes": args.atlas_side ** 2 * 4,
                                  "full_image_texels": area, "area_fraction": area / args.atlas_side ** 2,
                                  "necessary_constraints_met": (len(rows) <= args.max_assets and
                                      area <= args.atlas_side ** 2 and
                                      all(max(r["prepared_pixels"]) <= min(args.max_registered_side, args.atlas_side) for r in rows)),
                                  "sufficient_for_packing_or_residency": False,
                                  "limitations": "Area/side/count checks only: no actual packing, fragmentation, padding, other scene resources, coverage atlas, renderer capacity or GPU residency proof."},
        "recipes": [{"id": r["id"], "system": r["system"]} for r in recipes],
        "within_configured_limits": not limits, "limit_failures": limits,
        "resolution_warnings": warnings, "runtime_qualified": False,
        "limits": ["Crop sample counts are geometric estimates, not perceptual sharpness or contrast evidence.",
                   "Oversampling does not guarantee visual quality; a smaller crop can need fewer samples than the full control face.",
                   "Recipes reserve geometry only; native state, input, labels, focus and high-contrast fallback still require native integration checks.",
                   "No native scene, renderer, accessibility, GPU, DAW or performance qualification is performed."]}
    return output, report


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--kit", choices=("03", "04"), default="03")
    parser.add_argument("--manifest")
    parser.add_argument("--recipes")
    parser.add_argument("--output")
    parser.add_argument("--runtime-side", type=bounded_integer(1, 16384), default=256)
    parser.add_argument("--body-ratio", type=bounded_number(0.35, 0.85), default=0.74,
                        help="KnobStyle bodyRatio, within its native clamp range")
    parser.add_argument("--knob-dips", nargs="+", type=bounded_number(8, 4096), default=[48, 88, 128])
    parser.add_argument("--scales", nargs="+", type=bounded_number(1, 800), default=[100, 150, 200],
                        help="device scale percentages")
    parser.add_argument("--max-original-side", type=bounded_integer(1, 65536), default=4096)
    parser.add_argument("--max-registered-side", type=bounded_integer(1, 16384), default=2048)
    parser.add_argument("--atlas-side", type=bounded_integer(1, 16384), default=2048)
    parser.add_argument("--max-assets", type=bounded_integer(1, 4096), default=256)
    parser.add_argument("--max-prepared-bytes", type=bounded_integer(1, 2 ** 40), default=16 * 1024 * 1024)
    parser.add_argument("--max-decoded-bytes", type=bounded_integer(1, 2 ** 40), default=64 * 1024 * 1024)
    args = parser.parse_args(argv)
    kit_directory = f"assets/visual-kit/v{int(args.kit)}"
    args.manifest = args.manifest or f"{kit_directory}/manifest.json"
    args.recipes = args.recipes or f"{kit_directory}/design-recipes.json"
    args.output = args.output or f"{kit_directory}/budget.json"
    if len(args.knob_dips) > 32 or len(args.scales) > 32:
        parser.error("at most 32 knob diameters and 32 scales are supported")
    try:
        output, report = make_report(args)
        output.parent.mkdir(parents=True, exist_ok=True)
        output.write_text(json.dumps(report, indent=2, allow_nan=False) + "\n", encoding="utf-8", newline="\n")
    except (AssertionError, KeyError, TypeError, ValueError, OSError, struct.error) as error:
        parser.error(f"preflight refused: {error or type(error).__name__}")
    print(f"{output.relative_to(ROOT).as_posix()}: {len(report['assets'])} assets, "
          f"{report['totals']['prepared_rgba_bytes']} prepared RGBA bytes; "
          f"{len(report['limit_failures'])} budget failures, {len(report['resolution_warnings'])} resolution warnings; estimate only")
    return 0 if report["within_configured_limits"] else 1


if __name__ == "__main__":
    sys.exit(main())
