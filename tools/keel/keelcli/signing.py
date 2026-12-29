"""Authenticode signing of Windows binaries (docs/INSTALLER.md §8).

signtool signs with SHA-256 - from a certificate file, a certificate in a Windows certificate store (a
hardware token's included) or a signing service's client library - and Windows' own verification then
checks every file: Get-AuthenticodeSignature for the signature over the file's contents, and an
X509Chain for the certificate's trust. A file counts as signed only when Windows agrees. Nothing here
adds anything to a certificate store."""
from __future__ import annotations

import json
import os
import re
import shutil
import subprocess
from pathlib import Path

from .common import CliError

PASSWORD_VARIABLE = "KEEL_SIGN_PFX_PASSWORD"
SIGNTOOL_VARIABLE = "KEEL_SIGNTOOL"
_BATCH = 16  # files per signtool run, well inside Windows' command-line limit
_timestamp_noted = False

# Windows PowerShell, which every supported Windows has. The paths arrive as JSON in an environment
# variable, so no shell's quoting touches them, and the verdicts leave as UTF-8 JSON in the same order.
_VERIFY_SCRIPT = r"""
$ErrorActionPreference = 'Stop'
[Console]::OutputEncoding = New-Object System.Text.UTF8Encoding $false
$paths = ConvertFrom-Json $env:KEEL_VERIFY_PATHS
$results = foreach ($path in $paths) {
  $signature = Get-AuthenticodeSignature -LiteralPath $path
  $certificate = $signature.SignerCertificate
  $chain = @()
  if ($null -ne $certificate) {
    $builder = New-Object System.Security.Cryptography.X509Certificates.X509Chain
    $builder.ChainPolicy.RevocationMode = [System.Security.Cryptography.X509Certificates.X509RevocationMode]::NoCheck
    [void]$builder.Build($certificate)
    $chain = @($builder.ChainStatus | ForEach-Object { [string]$_.Status })
  }
  [pscustomobject]@{
    status = [string]$signature.Status
    message = [string]$signature.StatusMessage
    thumbprint = $(if ($null -ne $certificate) { $certificate.Thumbprint } else { '' })
    subject = $(if ($null -ne $certificate) { $certificate.Subject } else { '' })
    timestamped = ($null -ne $signature.TimeStamperCertificate)
    chain = $chain
  }
}
ConvertTo-Json -InputObject @($results) -Depth 3 -Compress
"""


def add_arguments(parser) -> None:
    group = parser.add_argument_group("signing", "Authenticode signing with signtool, on Windows (docs/INSTALLER.md §8)")
    certificate = group.add_mutually_exclusive_group()
    certificate.add_argument("--pfx", help=f"a certificate file; its password, if it has one, comes from ${PASSWORD_VARIABLE}")
    certificate.add_argument("--thumbprint",
                             help="the SHA-1 thumbprint of a certificate in the current user's store, a hardware token's included")
    certificate.add_argument("--dlib", help="a signing service's client library (signtool /dlib), with --dlib-metadata")
    group.add_argument("--dlib-metadata", help="the signing service's metadata file (signtool /dmdf)")
    group.add_argument("--machine-store", action="store_true", help="find --thumbprint in the local machine's store")
    group.add_argument("--timestamp-url",
                       help="an RFC 3161 timestamp server; without one, a signature stops validating when its certificate expires")
    group.add_argument("--signtool", help=f"the signtool.exe to run (default: ${SIGNTOOL_VARIABLE}, then PATH, then the newest Windows SDK's)")
    group.add_argument("--allow-untrusted-root", action="store_true",
                       help="accept a certificate whose root this machine does not trust, such as a test certificate; "
                            "an unsigned or altered file still fails")


def wants_signing(args) -> bool:
    return bool(getattr(args, "pfx", None) or getattr(args, "thumbprint", None) or getattr(args, "dlib", None))


def find_signtool(explicit: str | None = None) -> Path | None:
    """signtool.exe: `explicit`, then $KEEL_SIGNTOOL, then PATH, then the newest Windows SDK's."""
    for configured in (explicit, os.environ.get(SIGNTOOL_VARIABLE)):
        if configured:
            path = Path(configured)
            if not path.is_file():
                raise CliError(f"signtool not found at {path}")
            return path
    on_path = shutil.which("signtool")
    if on_path:
        return Path(on_path)
    kits = Path(os.environ.get("ProgramFiles(x86)", r"C:\Program Files (x86)")) / "Windows Kits" / "10"
    versions = sorted(kits.glob("bin/10.*/x64/signtool.exe"),
                      key=lambda p: tuple(int(n) for n in re.findall(r"\d+", p.parent.parent.name)), reverse=True)
    if versions:
        return versions[0]
    kit = kits / "App Certification Kit" / "signtool.exe"
    return kit if kit.is_file() else None


def is_portable_executable(path: Path) -> bool:
    try:
        with open(path, "rb") as f:
            return f.read(2) == b"MZ"
    except OSError:
        return False


def portable_executables(paths) -> list[Path]:
    """The files among `paths` that Windows loads as code - executables, DLLs, plug-in binaries - known by
    their header rather than their extension, with folders (bundles) searched."""
    found = []
    for path in (Path(p) for p in paths):
        if path.is_dir():
            found.extend(f for f in sorted(path.rglob("*")) if f.is_file() and is_portable_executable(f))
        elif path.is_file() and is_portable_executable(path):
            found.append(path)
    return found


def expected_thumbprint(args) -> str | None:
    value = getattr(args, "thumbprint", None)
    if not value:
        return None
    thumbprint = re.sub(r"[\s:]", "", value).upper()
    if not re.fullmatch(r"[0-9A-F]{40}", thumbprint):
        raise CliError("--thumbprint takes a certificate's 40-digit SHA-1 thumbprint")
    return thumbprint


def sign(args, files, description: str | None = None, url: str | None = None) -> list[dict]:
    """Signs `files` in place as `args`' signing options say, then has Windows verify them. Raises CliError
    unless every file verifies, all signed by one certificate (the --thumbprint one when given)."""
    global _timestamp_noted
    files = [Path(f) for f in files]
    if not files:
        return []
    if os.name != "nt":
        raise CliError("signing needs Windows and signtool")
    signtool = find_signtool(getattr(args, "signtool", None))
    if signtool is None:
        raise CliError("signtool not found: install the Windows SDK's signing tools, or name signtool.exe with --signtool")
    command = [str(signtool), "sign", "/fd", "SHA256"]
    secret = None
    if args.pfx:
        if not Path(args.pfx).is_file():
            raise CliError(f"certificate file not found: {args.pfx}")
        command += ["/f", str(Path(args.pfx))]
        secret = os.environ.get(PASSWORD_VARIABLE)
        if secret is not None:
            command += ["/p", secret]
    elif args.thumbprint:
        command += ["/sha1", expected_thumbprint(args)] + (["/sm"] if args.machine_store else [])
    elif args.dlib:
        if not args.dlib_metadata:
            raise CliError("--dlib needs --dlib-metadata")
        command += ["/dlib", str(Path(args.dlib)), "/dmdf", str(Path(args.dlib_metadata))]
    else:
        raise CliError("say which certificate signs: --pfx, --thumbprint or --dlib")
    if args.timestamp_url:
        command += ["/tr", args.timestamp_url, "/td", "SHA256"]
    if description:
        command += ["/d", description]
    if url:
        command += ["/du", url]
    for start in range(0, len(files), _BATCH):
        result = subprocess.run(command + [str(f) for f in files[start:start + _BATCH]], capture_output=True, text=True)
        if result.returncode != 0:
            detail = f"{result.stdout}\n{result.stderr}".strip()
            if secret:
                detail = detail.replace(secret, "***")
            raise CliError(f"signtool failed ({result.returncode}):\n{detail}")
    verdicts = verify(files, allow_untrusted_root=args.allow_untrusted_root, expected=expected_thumbprint(args), same_signer=True)
    failed = [v for v in verdicts if not v["ok"]]
    if failed:
        raise CliError("signed, but Windows does not accept the result:\n" + "\n".join(describe(v) for v in failed))
    for verdict in verdicts:
        print(describe(verdict))
    if not args.timestamp_url and not _timestamp_noted:
        _timestamp_noted = True
        print("sign: not timestamped, so these signatures stop validating when the certificate expires (--timestamp-url)")
    return verdicts


def verify(files, allow_untrusted_root: bool = False, expected: str | None = None, same_signer: bool = False) -> list[dict]:
    """Windows' verdict on each file, in order: status, signer subject and thumbprint, timestamped, the
    certificate chain's problems, and whether it is acceptable (`ok`) with the reason when it is not."""
    files = [Path(f) for f in files]
    if os.name != "nt":
        raise CliError("verifying Authenticode signatures needs Windows")
    if not files:
        return []
    environment = dict(os.environ, KEEL_VERIFY_PATHS=json.dumps([str(f.resolve()) for f in files]))
    result = subprocess.run(["powershell.exe", "-NoLogo", "-NoProfile", "-NonInteractive", "-Command", _VERIFY_SCRIPT],
                            capture_output=True, env=environment)
    output = result.stdout.decode("utf-8-sig", errors="replace").strip()
    if result.returncode != 0 or not output:
        raise CliError("Windows could not verify the signatures: " + result.stderr.decode("utf-8", errors="replace").strip())
    raw_verdicts = json.loads(output)
    if isinstance(raw_verdicts, dict):
        raw_verdicts = [raw_verdicts]
    if len(raw_verdicts) != len(files):
        raise CliError(f"Windows verified {len(raw_verdicts)} of {len(files)} files")
    verdicts = []
    signers = set()
    for path, raw in zip(files, raw_verdicts):
        chain = raw.get("chain") or []
        if isinstance(chain, str):
            chain = [chain]
        verdict = {"path": str(path), "status": raw.get("status") or "", "thumbprint": (raw.get("thumbprint") or "").upper(),
                   "subject": raw.get("subject") or "", "timestamped": bool(raw.get("timestamped")), "chain": chain,
                   "ok": False, "reason": ""}
        status = verdict["status"]
        if status == "Valid":
            verdict["ok"] = True
        elif status == "NotSigned":
            verdict["reason"] = "not signed"
        elif status == "HashMismatch":
            verdict["reason"] = "the file changed after it was signed"
        elif verdict["thumbprint"] and set(chain) == {"UntrustedRoot"}:
            if allow_untrusted_root:
                verdict["ok"] = True
                verdict["reason"] = "its root is not trusted on this machine (accepted: --allow-untrusted-root)"
            else:
                verdict["reason"] = "signed by a certificate whose root this machine does not trust (a test certificate?)"
        else:
            problems = ", ".join(chain) or "none reported"
            verdict["reason"] = f"{status}: {raw.get('message') or 'Windows does not accept the signature'} (certificate chain: {problems})"
        if verdict["ok"] and expected and verdict["thumbprint"] != expected:
            verdict["ok"] = False
            verdict["reason"] = f"signed by {verdict['thumbprint']}, not {expected}"
        if verdict["thumbprint"]:
            signers.add(verdict["thumbprint"])
        verdicts.append(verdict)
    if same_signer and len(signers) > 1:
        for verdict in verdicts:
            verdict["ok"] = False
            verdict["reason"] = "the files are signed by different certificates: " + ", ".join(sorted(signers))
    return verdicts


def describe(verdict: dict) -> str:
    signer = f"{verdict['subject']} ({verdict['thumbprint']})" if verdict["thumbprint"] else "no signature"
    stamp = ", timestamped" if verdict["timestamped"] else ""
    reason = f" - {verdict['reason']}" if verdict["reason"] else ""
    return f"{'signed' if verdict['ok'] else 'FAILED'} {verdict['path']}: {signer}{stamp}{reason}"
