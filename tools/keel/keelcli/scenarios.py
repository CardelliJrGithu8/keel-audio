"""Scenario generation shared by `keel profile` and `keel trace`: a model is described through
keel-render (`--params --json`), then a scenario file is written next to its inputs: white noise
(16-bit WAV, the `wave` module) for models with an audio input, a held chord for models with a
note port. Both are deterministic (seeded) so two runs measure the same work."""
import array
import json
import random
import re
import sys
import wave
from pathlib import Path

from .common import CliError, render_tool, write_json
from .common import run as run_process


def model_slug(model: str) -> str:
    """A directory name for a model: "keel.PolySynth" -> "keel.PolySynth", odd characters replaced."""
    return re.sub(r"[^A-Za-z0-9_.-]", "_", model) or "model"


def describe_model(args, model: str, default_config: str) -> dict:
    tool = render_tool(args, default_config)
    result = run_process([tool, "--params", model, "--json"], capture=True, check=False)
    if result.returncode != 0:
        sys.stderr.write(result.stderr)
        raise CliError(f"unknown model {model} (keel params list)")
    return json.loads(result.stdout)


def write_noise_wav(path: Path, seconds: float, sample_rate: int, channels: int, seed: int = 1, level: float = 0.25) -> int:
    rng = random.Random(seed)
    frames = max(1, int(seconds * sample_rate))
    amplitude = int(level * 32767)
    samples = array.array("h", (rng.randint(-amplitude, amplitude) for _ in range(frames * channels)))
    if sys.byteorder == "big":
        samples.byteswap()
    with wave.open(str(path), "wb") as w:
        w.setnchannels(channels)
        w.setsampwidth(2)
        w.setframerate(sample_rate)
        w.writeframes(samples.tobytes())
    return frames


def add_scenario_options(parser) -> None:
    parser.add_argument("--seconds", type=float, default=2.0, help="length of the generated scenario (default 2)")
    parser.add_argument("--sample-rate", type=int, default=48000)
    parser.add_argument("--block", type=int, default=512, help="maximum (and fixed) block size (default 512)")
    parser.add_argument("--random-blocks", action="store_true", help="random block sizes between 1 and --block")
    parser.add_argument("--layout", default="stereo", help="channel layout (default stereo)")
    parser.add_argument("--kind", choices=["auto", "effect", "instrument"], default="auto",
                        help="effect: noise input, no notes; instrument: notes, no input (default: from the spec)")
    parser.add_argument("--voices", type=int, default=8, help="held notes for instruments (default 8)")
    parser.add_argument("--scenario", help="use this scenario file instead of generating one")


def channels_of(layout: str) -> int:
    if layout == "mono":
        return 1
    if layout == "stereo":
        return 2
    if layout.startswith("discrete-"):
        return int(layout.split("-", 1)[1])
    return 2


def generate(args, model: str, info: dict, out_dir: Path) -> Path:
    """Writes <out_dir>/scenario.json (and input.wav when the model takes audio); returns its path."""
    out_dir.mkdir(parents=True, exist_ok=True)
    if args.scenario:
        return Path(args.scenario)
    wants_input = info.get("audioInputs", 0) > 0
    wants_notes = info.get("notePorts", 0) > 0
    if args.kind == "effect":
        wants_input, wants_notes = True, False
    elif args.kind == "instrument":
        wants_input, wants_notes = False, True
    scenario = {
        "model": model,
        "sampleRate": args.sample_rate,
        "maxFrames": args.block,
        "layout": args.layout,
        "blocks": {"kind": "random", "min": 1, "max": args.block, "seed": 7} if args.random_blocks
        else {"kind": "fixed", "size": args.block},
        "duration": args.seconds,
        # The ids this scenario was written against. keel-render refuses to host it with a table that
        # lacks any of them - a binary left over from before a model change - instead of rendering an
        # audition of the wrong model (Bad Memory, 2026-09-19).
        "parameters": [p["id"] for p in info.get("parameters", [])],
    }
    if wants_input:
        write_noise_wav(out_dir / "input.wav", args.seconds, args.sample_rate, channels_of(args.layout))
        scenario["inputs"] = {"main": "input.wav"}
    if wants_notes:
        notes = []
        for i in range(max(1, args.voices)):
            on = round(0.05 + 0.05 * i, 3)
            off = round(max(on + 0.1, args.seconds - 0.3), 3)
            key = 36 + (i * 7) % 36
            notes.append({"at": on, "on": key, "velocity": 0.8})
            notes.append({"at": off, "off": key})
        scenario["notes"] = sorted(notes, key=lambda n: n["at"])
    path = out_dir / "scenario.json"
    write_json(path, scenario)
    return path
