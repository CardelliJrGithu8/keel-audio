# ADR-0048 — The Windows installer: Keel's own Setup program on Windows' own APIs, its identity the product's Spec, signing verified by Windows

Status: accepted (M60a, 2026-09-14); an installation on a fresh machine, signed with the owner's
certificate, remains open.
Amends: ADR-0012 (dependency policy), ADR-0021 (tooling).

## Context

`keel package` made a zip. A person installing a plug-in expects a Setup program that puts the bundles
where their hosts look, lists the product under Settings > Apps, replaces an earlier version without
losing their work and uninstalls cleanly. A studio's deployment tool expects the same without a window,
with exit codes it understands. Windows and hosts expect signed binaries.

The constraints were Keel's own: the dependency policy (no other party's code or licence terms in a
product's release without a strong reason), the originality rule, and tests that really install, upgrade
and uninstall without administrator rights and without touching the computer that runs them. This
repository also had a lesson to offer: files written where nobody looks fail silently. The desktop app this
work was done in virtualises new folders under `%LOCALAPPDATA%`, and bundles built there were invisible to
Ableton Live.

## Options

- **A (chosen):** Keel's own Setup program. A Win32 program on Windows' own APIs - CNG hashing, the
  Compression API, the registry and the shell - with its payload appended, and an engine that runs under a
  test root in the tests.
- **B:** Inno Setup. Mature and scriptable. Rejected: a second toolchain and script language in every
  product's release, and terms for commercial use that changed with version 6.5 (as published when this was
  decided, commercial users are asked to buy a licence). Terms that changed once can change again under a
  shipped product.
- **C:** WiX Toolset and an MSI package, whose Windows Installer semantics deployment tools know. Rejected:
  as published when this was decided, its releases ask users to accept maintenance-fee terms with a fee
  above a revenue threshold, and MSI's authoring model - upgrade codes, components, custom actions - is a
  large surface for what a plug-in installation needs.
- **D:** NSIS. Permissively licensed, but its runtime and plug-ins are third-party code inside every Setup
  program, written in a script language of their own. Rejected by the dependency policy's default.
- **E:** MSIX. Rejected: a packaged application's file writes are confined to its own container and
  folders, and hosts scan `%CommonProgramFiles%\VST3` and `\CLAP`.

## Decision

- **Programs.** `keel_installer_core` (path and version rules, the payload format, hashing and compression,
  the uninstall entry, the install record, the engine), `keel-installer-stub` (the Setup program, and the
  uninstaller when it carries no payload) and `keel-pack`, all from `keel_add_installer_tools()`, the same
  helper in the checkout and in the installed SDK. `keel package --installer` and `keel sign` drive them.
- **Identity.** The product model's Spec, read from the built model: the id keys the uninstall entry and
  finds an earlier version, the vendor and the name name the folders, and the version orders upgrades. No
  option overrides it, so a product cannot switch between two identities.
- **Scope.** Installations for every user of the computer, into the folders the formats name, with an
  uninstall entry. Every file is checked against its SHA-256 before it reaches its destination and replaced
  through a rename; the whole installation rolls back on a failure or a cancellation. A file a host holds is
  a question, and a restart finishes it when the person says so. A downgrade is refused. The uninstaller
  removes what the install record lists and nothing else.
- **Format.** The payload follows the executable image, with a 56-byte trailer that is found in front of
  the certificate table once the program is signed. A Setup program is signed like any other executable, and
  its signature covers its payload.
- **Signing.** `signtool` from the Windows SDK - a developer tool, not shipped - with a certificate from a
  store or hardware token, a signing service or a file; Windows verifies every signature before it is
  reported. The tests sign with a throwaway certificate file and add nothing to a certificate store.
- **What ships.** Never debug information or linker by-products; the PDBs go into a symbols archive.
- **Tests.** A test root puts every folder under one directory and the registry into a private hive, so the
  engine, the programs and the command line install, upgrade and uninstall for real in every build leg and
  in the SDK leg.

## Consequences

- No other party's code, runtime or licence term is in a Keel product's Setup program, and the whole path
  from a build tree to an installed and uninstalled product runs in the tests.
- Keel maintains an installer: about 3 600 lines of C++ and a small binary format. A new requirement -
  per-user installations, an MSI for enterprise deployment, repair - extends it, or a successor to this ADR
  replaces it.
- The wizard is plain: Windows' own controls, without a product's branding.
- Open: an installation on a fresh, non-development computer signed with the owner's certificate and
  timestamped; symbols for Release builds, whose link has no debug information; an AppUserModelID supplied
  by the product.
