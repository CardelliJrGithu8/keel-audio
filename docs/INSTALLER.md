# Keel — The Windows installer

Status: M60a (2026-09-14), Windows 10 and 11 on x64. The decision and the options it was weighed against
are [ADR-0048](adr/0048-windows-installer.md); the command lines are in [TOOLING.md](TOOLING.md).

A product ships on Windows as one Setup program. It installs the plug-ins and the application for every
user of the computer, lists the product under Settings > Apps, upgrades an earlier version in place and
uninstalls exactly what it installed. It is Keel's own code on Windows' own APIs; nothing else runs inside
it.

## 1. What an installation is

| What | Where |
|---|---|
| The VST3 bundle | `%CommonProgramFiles%\VST3\<bundle>.vst3`, where VST3 hosts look |
| The CLAP bundle | `%CommonProgramFiles%\CLAP\<bundle>.clap`, where CLAP hosts look |
| The standalone app, the uninstaller and the install record | `%ProgramFiles%\<vendor>\<product>` |
| A Start menu shortcut, when the app is installed | the all-users Start menu, `Programs\<vendor>\<product>.lnk` |
| The uninstall entry | `HKLM\SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\<Spec id>`, in the 64-bit view |

`<vendor>`, `<product>` and the Spec id are the product model's `processor::Spec` fields `vendor`, `name`
and `id`; a character Windows refuses in a folder name becomes `_`.

Nothing is installed into a person's profile, and nothing a product writes while it runs is part of an
installation: user presets live under `%APPDATA%\<vendor>\<product>\Presets` ([PRESETS.md](PRESETS.md) §1).
An upgrade or an uninstall cannot touch them, because the uninstaller removes only what its install record
lists (§5).

## 2. Building a Setup program

```
keel package "Tape Delay" --app tape-delay --installer [--license EULA.txt] [--readme README.txt] [signing options]
```

`keel package` finds the bundles in `<build>/plugins/<config>/` and the app in `<build>/apps/<config>/`, as
it does for the zip, and asks the build's `keel-render` for the product's identity:
`keel-render --params <model> --json` reports the Spec's `id`, `name`, `vendor`, `version` and `url`. The
model is the one whose Spec name is the bundle name, or the one `--model` names. The Setup program therefore
cannot disagree with the plug-ins it carries, and a `--version` given with `--installer` must be the Spec's.

The Setup program offers one component per artifact - the VST3 plug-in, the CLAP plug-in and the standalone
application - all selected by default; a `--readme` file is always installed into the product folder.

Debug information and linker by-products (`.pdb`, `.ilk`, `.exp`, `.lib`) are never packaged, in the zip or
in the Setup program. The PDBs of the packaged binaries go into `<name>-<version>-win-x64-symbols.zip`,
each under `<pdb>/<GUID and age>/<pdb>`, the layout a symbol path (`srv*<folder>`) reads: a crash in a
shipped build is read with exactly that build's symbols. The archive is for the vendor, not for
distribution. Release builds link without debug information today, so a Release package has no symbols
archive.

`keel package` writes an installer spec and runs `keel-pack` on it. `keel-pack` and the program it builds
on, `keel-installer-stub`, are in `<build>/tools/<config>/`, made by `keel_add_installer_tools()`
([SDK.md](SDK.md) §2). The spec is JSON:

| Field | |
|---|---|
| `format`, `formatVersion` | `"keel-installer-spec"`, `1` |
| `product` | `id`, `name`, `vendor`, `version`, `url` |
| `license` | a UTF-8 text file shown for acceptance before anything is installed, or empty |
| `stub` | the program the payload is appended to |
| `uninstaller` | the program installed as `Uninstall <product>.exe`: the stub, or a signed copy of it |
| `output` | the Setup program to write |
| `application` | the app's file name in the product folder, for its shortcut, or empty |
| `compress` | LZMS for every file it makes smaller |
| `components` | `id`, `title`, `description`, `default`, `required`, and `files`: `source`, `root` (`vst3`, `clap` or `product`) and `path` under the root. The id `core` is the uninstaller's |

`keel-pack` hashes every file as it will be installed (SHA-256), compresses it with LZMS when that makes it
smaller, and appends the payload to a copy of the stub:

```
[the stub's executable image]
"KEELPAY1" | manifest size (u32) | manifest | the files' data
payload offset (u64) | payload size (u64) | SHA-256 of the payload | "KEELEND1"     <- the trailer, 56 bytes
[the Authenticode certificate table, once the program is signed]
```

The manifest is binary and versioned: the product, the licence text, the components, then for each file its
component, root, relative path, size, data offset, stored size, method and SHA-256, then the application and
the uninstaller. `keel-pack` refuses two files at one destination and every unsafe path (absolute, with a
drive, a backslash or `..`, a wildcard or control character, a Windows device name such as `NUL.txt`, or a
segment ending in a dot or a space). It reads the result back the way the Setup program will, and only then
writes it, through a temporary file and a rename.

Signing appends the certificate table after the trailer, padded to eight bytes. The Setup program reads its
PE security directory to find where the table begins and looks for the trailer just before it. An
Authenticode signature covers everything except the certificate table, the checksum and the table's
directory entry, so it covers the payload: an altered payload fails Windows' verification of a signed Setup
program, and every Setup program checks the payload's SHA-256 before it installs anything.

## 3. The Setup program

One program is both: with a payload it is the Setup program, and the same program without one is the
uninstaller the installation leaves behind. It is a Win32 program with Windows' standard controls, so the
keyboard, screen readers, the system's theme and its scaling work; it runs no Keel runtime and no
third-party code.

- **Rights.** It starts with the rights of the person who ran it - its manifest says `asInvoker`, which also
  keeps Windows from guessing that a file named "Setup" wants administrator rights - and asks for
  administrator rights through UAC when it installs or uninstalls: it starts itself again elevated and
  passes its options on.
- **DLLs.** Windows loads the DLLs it imports, and any it loads later, from `System32` only
  (`/DEPENDENTLOADFLAG` and `SetDefaultDllDirectories`): a DLL planted beside a downloaded Setup program is
  not loaded with the rights the installation was given. It imports only Windows' own DLLs and links the C
  runtime statically, so a computer without the Visual C++ runtime installs a product.
- **Its payload.** It maps its own file read-only and checks the payload's SHA-256 and its manifest before
  it shows anything; a damaged download says so.
- **The wizard.** Welcome; the licence, when the product has one, with Next enabled once it is accepted; the
  components and the space they need, when there is a choice; progress; finish. A file that a running
  program holds - a host with the plug-in loaded - is a question: Try Again after closing the program,
  Continue to replace the file when Windows restarts, or Cancel to undo the whole installation.

| Setup option | |
|---|---|
| `/quiet`, `/q` | no window; a held file is retried three times, two seconds apart, and then replaced when Windows restarts |
| `/components=vst3,clap,app` | exactly these components and the required ones; an unknown id is exit code 87 |
| `/allowdowngrade` | install over a newer version |
| `/log=<file>` | where the log goes; by default `%TEMP%\<product> install.log` |
| `/root=<folder>` | a test root (§9): every folder under this one, a private registry hive, no elevation and no restarts |

The uninstaller takes `/quiet`, `/log=<file>`, and `/root=<folder>` with `/from=<product folder>`. Paths
may use either separator. The exit codes are Windows Installer's, which deployment tools already read:

| Code | Meaning |
|---|---|
| 0 | done |
| 87 | an unknown option or component |
| 1602 | cancelled; nothing of the installation remains |
| 1603 | failed; the message and the log say why, and nothing of the installation remains |
| 1638 | a newer version is installed |
| 3010 | done; a file is replaced or removed when Windows restarts |

## 4. Installing

1. **The earlier installation.** The uninstall entry's `InstallLocation`, or the usual folder, holds its
   install record. A record for another product, or one whose folders are not this computer's plug-in and
   program folders, is not used to remove anything. A newer installed version refuses the installation
   (1638) unless `/allowdowngrade`.
2. **Space.** The sizes of the selected files, per volume and with a megabyte to spare, are checked before a
   file moves.
3. **Files.** The folders are created. For each file the data is expanded and its SHA-256 checked against
   the manifest - damaged data never reaches a destination - then written as `<file>.keel-new`; the file it
   replaces is moved aside as `<file>.keel-old` and the new one renamed into place.
4. **A file in use** is the question of §3; a file that cannot be replaced for another reason fails the
   installation.
5. **A failure or a cancellation** undoes everything in reverse order: new files removed, replaced files
   moved back, created folders removed.
6. **Once every file is in place**, the replaced copies go; the earlier version's files that this version
   does not have are removed, with the folders they leave empty; the shortcut is made; the install record is
   written, through a temporary file and a rename; and the uninstall entry is written last: name, version,
   publisher, location, the uninstall and quiet uninstall commands, icon, web page, date and size, with
   Modify and Repair turned off because running the Setup program again is both. If only the uninstall
   entry cannot be written, the installation is kept and the message names the uninstaller.

## 5. The install record

`install-record.txt` in the product folder is UTF-8 text a person can read:

```
keel-install-record 1
product com.acme-audio.tape-delay
name Tape Delay
vendor Acme Audio
version 1.2.0
root vst3 C:\Program Files\Common Files\VST3
root clap C:\Program Files\Common Files\CLAP
root product C:\Program Files\Acme Audio\Tape Delay
file vst3 1843200 <SHA-256> Tape Delay.vst3/Contents/x86_64-win/Tape Delay.vst3
file product 2310144 <SHA-256> tape-delay.exe
directory C:\Program Files\Acme Audio
directory C:\Program Files\Acme Audio\Tape Delay
shortcut C:\ProgramData\Microsoft\Windows\Start Menu\Programs\Acme Audio\Tape Delay.lnk
shortcut-directory C:\ProgramData\Microsoft\Windows\Start Menu\Programs\Acme Audio
```

It lists what the installation made: the roots, each file with its size and hash, the folders it created,
the shortcut and the Start menu folder it created. It is read strictly - an unknown line, a file path that
climbs out of its root or a root that is not absolute is refused - because an uninstaller acting on a
damaged record would delete the wrong things.

## 6. Upgrades, downgrades and uninstalling

- **Upgrading** is installing a later version, or the same one again, which changes the components with
  `/components`. It happens in place: what a person added to the product folder stays, and what the new
  version no longer has is removed.
- **Downgrading** is refused unless asked for (§3).
- **Uninstalling** removes the files the record lists, the folders the installation created once they are
  empty, the shortcut, the record and the uninstall entry, and nothing else: a file a person saved in the
  product folder stays, and so does the folder. On a computer the uninstaller copies itself to the temporary
  folder, starts the copy and exits with 0, because a running program cannot remove its own file; the copy
  does the work and is removed when Windows restarts. A deployment tool that must wait for the removal waits
  for the uninstall entry to disappear.
- **Identity.** The Spec id is the installation's identity: the uninstall entry's key and how a later version
  finds this one. Renaming the vendor or the product moves the product folder at the next upgrade. Changing
  the id makes a second product in Settings > Apps beside the first, and hosts already treat it as a
  different plug-in ([SDK.md](SDK.md) §5). No option gives an installation another identity.

## 7. Limits

- Installations for every user of an x64 Windows 10 or 11 computer, which need administrator rights. There
  are no per-user installations and no Windows Installer (MSI) package.
- Each file is expanded in memory: at most 1 GB per file and 100 000 files. At most eight components a
  person chooses from, as many as the components page shows.
- No repair or modify entry (run the Setup program again) and no custom actions.
- A Start menu shortcut only for the standalone app, with Windows' default AppUserModelID. A product that
  needs its own will supply it through its model like its identity; it will not be derived from the vendor
  and the name.
- SmartScreen may warn about a downloaded Setup program until its signing certificate has a reputation, and
  an unsigned one keeps that risk.

## 8. Signing

Signing is Authenticode through `signtool` from the Windows SDK, with SHA-256 digests. `keel package` signs
when it is given a certificate; `keel sign` signs files and bundles on their own, and `keel sign --verify`
checks them.

| Option | |
|---|---|
| `--thumbprint <SHA-1>` | a certificate in the current user's store (`--machine-store`: the computer's), a hardware token's included |
| `--dlib <dll> --dlib-metadata <json>` | a signing service's signtool client library |
| `--pfx <file>` | a certificate file; its password, if it has one, comes from `KEEL_SIGN_PFX_PASSWORD`, never the command line |
| `--timestamp-url <url>` | an RFC 3161 timestamp, without which a signature stops validating when its certificate expires |
| `--signtool <exe>` | the signtool to run; by default `KEEL_SIGNTOOL`, then PATH, then the newest Windows SDK's |

Publicly trusted code-signing certificates keep their keys in hardware or in a signing service, so a release
is signed with `--thumbprint` or `--dlib` and a timestamp; `--pfx` serves test and internal certificates.
Given a certificate, `keel package` signs copies - never the build's own files - of every binary in the
bundles and of the app, then the uninstaller before it is packed and the Setup program after, with the
product's name as the description Windows shows.

Windows verifies every signature before `keel` reports it: `Get-AuthenticodeSignature` checks the signature
over the file and an `X509Chain` the certificate's trust. A file counts as signed when Windows says `Valid`.
`--allow-untrusted-root` also accepts a chain whose only problem is a root this computer does not trust, as a
test certificate's is, and nothing else: an unsigned or altered file, or an expired certificate, still fails.
Files signed together must share one signer, the `--thumbprint` one when it is given.

Keel holds no certificate. Signing a release needs Cardelli Plugins' code-signing certificate and a
timestamp server. The tests sign with a throwaway self-signed certificate that OpenSSL writes into a
temporary folder; nothing is added to a certificate store.

## 9. How it is tested

Everything runs without administrator rights and without touching the computer. A **test root** gives the
engine every folder under one directory and a private registry hive (`RegLoadAppKey`), so the code that
writes Program Files and HKLM on a computer writes a temporary folder in the tests.

| Where | What |
|---|---|
| `keel_installer_tests` (`tools/installer/tests`) | the path, folder-name and version rules; the manifest round trip and its refusals; the trailer found with and without a certificate table; SHA-256 and LZMS; the uninstall entry in a private hive; the record's strictness; the engine installing, upgrading and removing a dropped file, refusing a downgrade, rolling everything back when a held file is cancelled, retrying it, refusing damaged data, changing components, uninstalling, and refusing a record that names other folders; then `keel-pack` and the Setup program end to end with forward-slash paths, a component choice, an unknown component and the uninstaller run from a copy |
| `keel_cli_tests` | `keel package --installer` on Keel Reference Chain, signed with a throwaway certificate: the Setup program installs under a test root, Windows verifies the Setup program and every installed binary, and the uninstaller removes it all; `keel sign --verify` refuses an untrusted root unless told, another signer, an altered file and an unsigned one |
| The SDK leg | each product built against the installed SDK builds its Setup program with the installed CLI and the SDK's installer sources, installs it under a test root and uninstalls it |

Not tested automatically: an elevated installation into the real Program Files and HKLM (the test roots run
the same code with other folders), the wizard's pages, which are checked by hand, and SmartScreen.
