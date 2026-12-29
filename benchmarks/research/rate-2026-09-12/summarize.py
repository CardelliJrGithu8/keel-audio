"""Summarize the captured original KEEL SRC fixtures; no external numerical dependency."""
import hashlib
import json
import re
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
rows = []
for compiler in ("msvc", "clangcl"):
    for configuration in ("guarded", "release"):
        for fixture, columns in (("tones", ("passband_error_db", "passband_residual_db", "stopband_db", "radius", "table_bytes")),
                                 ("response", ("passband_error_db", "stopband_db"))):
            path = HERE / f"{compiler}-{configuration}-{fixture}.log"
            matches = [line.split(",") for line in path.read_text(encoding="utf-8").splitlines()
                       if re.match(r"^\d+,\d+,", line)]
            assert len(matches) == 9, path
            for values in matches:
                row = dict(compiler=compiler, configuration=configuration, fixture=fixture,
                           input_rate=int(values[0]), output_rate=int(values[1]))
                row.update(zip(columns, map(float, values[2:])))
                if row["output_rate"] >= row["input_rate"]:
                    row["stopband_db"] = None  # No below-source-Nyquist input stopband for upsampling.
                rows.append(row)
summary = {
    "date": "2026-09-12",
    "platform": "Windows x64",
    "cpu": "Intel Core i9-14900HX",
    "compilers": {"msvc": "19.44.35228.0", "clangcl": "22.1.8"},
    "quality_rows": rows,
    "worst_dense_passband_error_db": max(r["passband_error_db"] for r in rows if r["fixture"] == "response"),
    "worst_dense_stopband_db": max(r["stopband_db"] for r in rows if r["fixture"] == "response" and r["stopband_db"] is not None),
    "worst_tone_passband_residual_db": max(r["passband_residual_db"] for r in rows if r["fixture"] == "tones"),
    "worst_tone_stopband_db": max(r["stopband_db"] for r in rows if r["fixture"] == "tones" and r["stopband_db"] is not None),
}
sources = ["keel/dsp/include/keel/dsp/rate_conversion_plan.hpp", "keel/dsp/include/keel/dsp/rate_converter.hpp",
           "keel/dsp/src/rate_conversion_plan.cpp", "keel/dsp/tests/rate_converter_test.cpp",
           "keel/dsp/tests/rate_response_test.cpp", "keel/dsp/bench/rate_converter_bench.cpp",
           "tests/conformance/processor/processor_conformance_test.cpp", "examples/rate_convert/main.cpp",
           "examples/rate_convert/CMakeLists.txt", "scripts/sdk_smoke.py"]
summary["source_sha256"] = {path: hashlib.sha256((ROOT / path).read_bytes()).hexdigest() for path in sources}
(HERE / "summary.json").write_text(json.dumps(summary, indent=2) + "\n", encoding="utf-8")
print(json.dumps({key: value for key, value in summary.items() if key.startswith("worst_")}, indent=2))
