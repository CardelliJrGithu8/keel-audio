# Contributing to Keel

Thank you for your interest. Bug reports, platform fixes (especially macOS and Linux), documentation
corrections and new DSP or UI work are all welcome.

## Before you start

For anything larger than a fix, open an issue first and describe what you want to change. Keel's
architecture has rules that are easier to discuss before the code is written. The rules are in
`docs/ARCHITECTURE.md`, `docs/REALTIME_SAFETY.md` and `docs/CODING_STANDARD.md`.

## What a change should carry

- **Original code.** Do not copy code, class structure, API shape or documentation from other audio
  frameworks. Public specifications, OS APIs and plug-in SDK interfaces belong only in their adapters.
- **Realtime safety.** Nothing reachable from an audio callback may allocate, lock, block, touch files
  or wait without a bound. The Guarded configuration checks this. Run your tests there.
- **Determinism.** Output must not depend on the host's block sizes or on the worker count. Add a
  block-partition test for new processing code.
- **Tests.** Every behaviour change comes with a test. DSP comes with a measurement of its accuracy and
  cost.
- **Builds.** Build and test at least the Guarded and Release configurations of one compiler:

  ```bat
  scripts\win-env.cmd cmake --preset win-msvc
  scripts\win-env.cmd cmake --build --preset win-msvc-guarded
  ctest --preset win-msvc-guarded
  scripts\win-env.cmd cmake --build --preset win-msvc-release
  ctest --preset win-msvc-release
  ```

  `python scripts/verify.py run` builds and runs only what your change reaches.
- **Documents.** If a change alters behaviour that a document describes, update the document in the
  same pull request.
- **Dependencies.** New third-party dependencies need a strong case (`docs/DEPENDENCIES.md`). They must
  be permissively licensed and compatible with the GPLv3.

## Contributor terms

Keel is dual-licensed: GPLv3 for everyone, and a commercial licence that Cardelli Plugins
grants to companies shipping closed-source products. To keep both possible, every contribution has to
be offered under terms that let Cardelli Plugins include it in both.

By opening a pull request, you agree that:

1. You wrote the contribution yourself, or you otherwise have the right to submit it under these
   terms. If your employer has rights in your work, you have its permission.
2. You license your contribution to the public under the GPLv3, the same as the rest of the project.
3. You also grant Cardelli Plugins a perpetual, worldwide, non-exclusive, royalty-free, irrevocable
   licence to use, modify, sublicense and distribute your contribution under any licence, including
   the commercial licence. This includes a licence under any patent claims of yours that the
   contribution necessarily infringes.
4. You keep the copyright in your contribution.

State in the pull request description: "I agree to the contributor terms in CONTRIBUTING.md."
A pull request without that sentence cannot be merged.

Do not submit code copied from other projects unless its licence is compatible with the GPLv3 and you
say where it came from.
