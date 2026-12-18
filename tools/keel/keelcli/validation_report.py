"""Automated validation evidence (M51-A1). A report never certifies a real DAW or editor."""
from datetime import datetime, timezone
import importlib.util
import json
import os
from pathlib import Path
import platform
import signal
import subprocess
import sys
import time

from . import __version__
from .common import CliError, REPO_ROOT, build_dir, bundle_paths, config_of, render_tool, sha256_of


def artifact(path: Path) -> dict:
    path = path.resolve()
    files = [path] if path.is_file() else sorted(p for p in path.rglob("*") if p.is_file())
    return {"path": str(path), "files": [
        {"path": p.name if path.is_file() else p.relative_to(path).as_posix(),
         "bytes": p.stat().st_size, "sha256": sha256_of(p)} for p in files]}


def project_revision() -> dict:
    """Caller project provenance; never substitute it for the SDK's source revision."""
    def git(*args):
        result = subprocess.run(["git", *args], capture_output=True, text=True, timeout=10)
        return result.stdout.strip() if result.returncode == 0 else None
    try:
        revision = git("rev-parse", "HEAD")
        dirty = git("status", "--porcelain", "--untracked-files=normal") if revision else None
        return {"revision": revision, "dirty": dirty != "" if dirty is not None else None}
    except (OSError, subprocess.TimeoutExpired):
        return {"revision": None, "dirty": None}


def validator_path(kind: str) -> Path | None:
    # Share discovery with the shipped launcher. Pin the discovered executable for this run.
    path = REPO_ROOT / "scripts" / f"validate_{kind}.py"
    spec = importlib.util.spec_from_file_location(f"keel_validator_{kind}", path)
    if spec is None or spec.loader is None:
        raise OSError(f"cannot load validator launcher: {path}")
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    found = module.find_validator()
    return Path(found).resolve() if found else None


def stop_tree(process):
    """Stop this step's process tree; return any cleanup failure for the evidence log."""
    errors = []
    try:
        if os.name == "nt":
            result = subprocess.run(["taskkill", "/PID", str(process.pid), "/T", "/F"],
                                    capture_output=True, text=True, errors="replace", timeout=10,
                                    creationflags=subprocess.CREATE_NO_WINDOW)
            if result.returncode != 0:
                detail = (result.stderr or result.stdout).strip()
                errors.append(f"taskkill exited {result.returncode}: {detail}")
        else:
            os.killpg(process.pid, signal.SIGKILL)
    except ProcessLookupError:
        pass
    except (OSError, subprocess.TimeoutExpired) as error:
        errors.append(str(error))
    # Reap the direct child even if the operating system refused tree cleanup.
    try:
        if process.poll() is None:
            process.kill()
        process.wait(timeout=10)
    except (OSError, subprocess.TimeoutExpired) as error:
        errors.append(str(error))
    return "; ".join(errors) if errors else None


class Session:
    def __init__(self, args):
        self.directory = Path(args.report).resolve()
        try:
            self.directory.mkdir(parents=True, exist_ok=False)
        except OSError as error:
            raise CliError(f"report needs a new writable directory: {self.directory}: {error}") from error
        self.timeout = args.timeout
        self.report = {
            "schemaVersion": 1, "scope": "automated-validation", "createdUtc": datetime.now(timezone.utc).isoformat(),
            "status": "not-run", "subject": {"model": args.model, "bundleName": args.name, "identity": None},
            "environment": {"os": platform.system(), "osVersion": platform.version(),
                            "machine": platform.machine(), "python": platform.python_version(),
                            "configuration": config_of(args, "Guarded")},
            "provenance": {"project": project_revision(), "cliVersion": __version__, "sdkVersion": None,
                           "sdkRevision": None, "artifacts": []},
            "requestedCycles": args.cycles, "steps": [],
            # The simulated host drives the model through the renderer; no step here loads the CLAP or
            # VST3 binary into a host, so adapter lifecycle stays unverified in every report.
            "unverified": ["real-daw", "editor-lifecycle", "format-adapter-lifecycle", "device-hardware",
                           "released-product-state-migration"],
        }

    def record(self, name, kind, status, reason, **extra):
        step = {"name": name, "kind": kind, "status": status, "reason": reason,
                "command": [], "exitCode": None, "elapsedSeconds": 0.0, "log": None,
                "toolVersion": None, "toolArtifact": None, **extra}
        self.report["steps"].append(step)
        print(f"[{status}] {name}: {reason}")
        return step

    def execute(self, name, kind, command):
        log_name = f"{len(self.report['steps']) + 1:02}-{name}.log"
        started = time.monotonic()
        result, reason, status = None, "command completed", "pass"
        process = None
        with (self.directory / log_name).open("wb") as log:
            try:
                process = subprocess.Popen([str(c) for c in command], stdout=log, stderr=subprocess.STDOUT,
                    start_new_session=os.name != "nt",
                    creationflags=(subprocess.CREATE_NEW_PROCESS_GROUP | subprocess.CREATE_NO_WINDOW) if os.name == "nt" else 0)
                result = process.wait(timeout=self.timeout)
                if result != 0:
                    status, reason = "fail", f"command exited {result}"
            except subprocess.TimeoutExpired:
                status, reason = "fail", f"timed out after {self.timeout} seconds"
                cleanup_error = stop_tree(process) if process is not None else None
                if cleanup_error:
                    reason += f"; process-tree cleanup failed (children may remain): {cleanup_error}"
            except OSError as error:
                status, reason = "fail", str(error)
            except KeyboardInterrupt:
                cleanup_error = stop_tree(process) if process is not None else None
                reason = "interrupted"
                if cleanup_error:
                    reason += f"; process-tree cleanup failed (children may remain): {cleanup_error}"
                self.record(name, kind, "fail", reason, command=[str(c) for c in command], log=log_name)
                raise
        return self.record(name, kind, status, reason, command=[str(c) for c in command], exitCode=result,
                           elapsedSeconds=round(time.monotonic() - started, 6), log=log_name)

    def finish(self):
        steps = self.report["steps"]
        validation = [s for s in steps if s["kind"] != "discovery"]
        if any(s["status"] == "fail" for s in steps):
            status = "fail"
        elif not any(s["status"] == "pass" for s in validation):
            status = "not-run"
        elif any(s["status"] == "skip" for s in validation):
            status = "partial"
        else:
            status = "pass"
        self.report["status"] = status
        self.report["counts"] = {s: sum(step["status"] == s for step in validation) for s in ("pass", "fail", "skip")}
        temporary = self.directory / "report.json.tmp"
        temporary.write_text(json.dumps(self.report, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
        temporary.replace(self.directory / "report.json")
        print(f"validate: {status.upper()} - {self.directory / 'report.json'}")
        return 0 if status in ("pass", "partial") else 4


def collect(args):
    session = Session(args)
    try:
        try:
            renderer = render_tool(args, "Guarded").resolve()
        except CliError as error:
            renderer = None
            if not args.no_render or not args.name:
                session.record("model-metadata", "discovery", "fail", str(error))
        identity = None
        if renderer is not None:
            session.report["provenance"]["artifacts"].append(artifact(renderer))
            step = session.execute("model-metadata", "discovery", [renderer, "--params", args.model, "--json"])
            if step["status"] == "pass":
                try:
                    candidate = json.loads((session.directory / step["log"]).read_text(encoding="utf-8"))
                    if not isinstance(candidate, dict) or candidate.get("model") != args.model or not isinstance(candidate.get("name"), str):
                        raise ValueError("renderer returned a different or invalid model identity")
                    identity = candidate
                    session.report["subject"]["identity"] = identity
                    session.report["provenance"]["sdkVersion"] = identity.get("sdkVersion")
                    if identity.get("guardCompiledIn") is not True:
                        session.report["unverified"].append("runtime-allocation-guard")
                except (ValueError, UnicodeError) as error:
                    step.update(status="fail", reason=f"invalid model metadata: {error}")
        name = args.name or (identity or {}).get("name")
        session.report["subject"]["bundleName"] = name
        if args.no_render:
            session.record("model-lifecycle", "simulated-host", "skip", "disabled by --no-render")
        elif renderer is None or identity is None:
            session.record("model-lifecycle", "simulated-host", "fail", "model discovery failed")
        else:
            step = session.execute("model-lifecycle", "simulated-host",
                                   [renderer, "--validate", args.model, "--cycles", args.cycles])
            step["toolVersion"] = identity.get("sdkVersion")
            step["reason"] += "; the model compiled into keel-render, not the CLAP or VST3 binaries"
        bundles = bundle_paths(build_dir(args), config_of(args, "Guarded"), name) if name else {}
        for kind in ("clap", "vst3"):
            if getattr(args, f"no_{kind}"):
                session.record(kind, "format-validator", "skip", f"disabled by --no-{kind}")
                session.report["unverified"].append(f"{kind}-format-validator")
                continue
            bundle = bundles.get(kind)
            if bundle is None or not bundle.exists():
                session.record(kind, "format-validator", "fail", f"bundle missing: {bundle}")
                continue
            session.report["provenance"]["artifacts"].append(artifact(bundle))
            validator = validator_path(kind)
            if validator is None:
                configured = os.environ.get(f"KEEL_{kind.upper()}_VALIDATOR")
                session.record(kind, "format-validator", "fail" if configured else "skip",
                               f"configured validator unavailable: {configured}" if configured else f"external {kind} validator unavailable")
                if not configured:
                    session.report["unverified"].append(f"{kind}-format-validator")
                continue
            launcher = REPO_ROOT / "scripts" / f"validate_{kind}.py"
            tool_identity = artifact(validator)
            session.report["provenance"]["artifacts"].append(artifact(launcher))
            step = session.execute(kind, "format-validator",
                [sys.executable, launcher, bundle.resolve(), "--validator", validator])
            step["toolArtifact"] = tool_identity
            # A hash identifies the actual tool even when it offers no machine-readable version.
            # Do not infer a validator version from its location or claim all internal tests ran.
            step["reason"] += "; see log for validator version and internal exclusions"
    except (OSError, ValueError) as error:
        session.record("collection", "discovery", "fail", str(error))
    except KeyboardInterrupt:
        session.record("collection", "discovery", "fail", "interrupted")
        session.finish()
        raise
    return session.finish()
