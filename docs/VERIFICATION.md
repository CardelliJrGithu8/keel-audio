# Verification: as much as a change needs, when it needs it

The owner's rule of 2026-11-25: *"We should perform comprehensive verification when it matters, rather than
repeatedly spending computational resources proving unrelated functionality remains unchanged."* And: *"Do not
default to Level 4 or Level 5 for routine development."* / *"Do not postpone high-risk verification simply for
performance reasons."* / *"Never report an unexecuted test as passed."*

This is how that is done here, for Claude and for Codex alike. The audit and the measurements behind it are in
docs/reviews/2026-11-25-verification-audit.md. The tool is `scripts/verify.py`; it works on any CMake and Ninja
tree, so a product outside this repository can use it by path (section 9).

## 1. The levels

| Level | Name | What runs | Typical cost here |
|---|---|---|---|
| 0 | static | the documentation and layering checks; nothing is compiled | seconds |
| 1 | build | the affected programs, built incrementally on the development leg | seconds |
| 2 | tests | the affected tests, on the development leg (clang-cl Guarded) | seconds to a few minutes |
| 3 | subsystem | the affected tests under both compilers, and what the kind of change asks for besides | minutes |
| 4 | four legs | both compilers, Guarded and Release: everything built; the tests the change reaches, or all | minutes, to a full gate |
| 5 | release | level 4 over everything, the sanitizer leg, the SDK leg, the fuzz build, the ODR audit | the longest |

The lowest level that is enough is chosen by the tool from what changed. Nobody picks level 4 by habit, and
nobody needs the owner's word for a routine choice.

## 2. Three questions, not one

- **`work`: what is enough to go on?** Asked after each step of a task. The answer is usually level 2: build and
  run the tests made from the changed files, on one leg.
- **`land`: what does a landing on `main` need?** Asked once per batch of related work, not per commit. Level 4:
  every target built on all four legs, because what lands is compiled by every session; the tests run are the
  ones the batch reaches, or all of them when the boundary cannot be trusted (section 4).
- **`release`: what does a delivery to the owner need?** Level 5, whatever changed.

What `work` leaves for `land` is written down as **owed** (section 6). A deferred check is a recorded debt.

## 3. How a change is read

`verify.py` asks git what differs from the trusted base (`main`), committed or not, and sorts each path:

| Kind | Which files | What it means |
|---|---|---|
| doc | `*.md`, `docs/`, licence and editor files | no compiler reads it: level 0 |
| build | `CMakeLists.txt`, `*.cmake`, presets, `cmake/`, `third_party/`, `scripts/win-env.cmd` | it decides what is built and how: it reaches everything |
| code | C and C++ sources and headers | it reaches the programs made from it |
| script | Python, PowerShell and shell | it reaches the tests that run it or import it |
| data | everything else (presets, images, goldens) | it reaches the tests of the component it is in |

**Which tests a file reaches** is not guessed from directory names. The build system is asked: for every test
ctest would run, Ninja's inputs and its dependency log give every source and header the test's program is
compiled and linked from, as the compiler reported them. A file outside that closure cannot change what the
program does. For files a program opens at run time the rule is by component: every tracked file under the
source directories a test's own sources live in is an input of that test. A project can add what neither can
see (`watch`, `proxies` in its `project.json`).

**What a change touches** raises the level where one green leg says least:

| Tag | Paths (short) | Consequence |
|---|---|---|
| concurrency, memory | `keel/rt`, executors, pools, the guard | level 3 at once; the affected tests under the sanitizer |
| platform | `*/windows/*`, `keel/ui/platform`, `keel/ui/gpu`, `devices` | level 3 at once; the platform suite run directly |
| plug-in interface | `formats/`, the host link | at a landing, the format validators |
| foundation | `keel/base`, `keel/testing`, `keel/bench` | at a landing, every test (scope "all") |
| build | see above | at a landing, every test |
| parameters, state, DSP, GUI | their modules | no extra: their reach is already wide by the closure |

## 4. When everything is verified

Scope "all" - every test on four legs - is chosen when the boundary "the tests it reaches" cannot be trusted or
is the whole suite anyway: a build-system change; a change in the foundation; a build tree that cannot describe
its tests; a release. And by a person or an agent, with `--level`, for the cases the owner listed: a significant
milestone, a substantial architectural change, a compiler or configuration change, an unexplained regression.

## 5. Before an expensive gate

Level 4 over everything and level 5 are expensive. Before starting one, the five questions of the owner's
initiative are answered - `verify.py plan --for land` prints the answers to the first three:

1. Why is this gate necessary?
2. Which modifications justify it?
3. Would a cheaper verification give sufficient confidence?
4. Has equivalent verification already been performed against unchanged inputs? (`verify.py land` looks first.)
5. Can it reasonably wait for the next milestone? If so it is owed, not run. A high-risk check is not deferred.

## 6. Evidence, and what is owed

Every result is written to a ledger in the repository's common git directory (`.git/keel-verify/`), shared by
every worktree on the machine and never committed. A report says of each check exactly one of five things:

| It says | It means |
|---|---|
| **passed** | it ran now and passed - or it passed before **on identical inputs**, and the report says which |
| **failed** | it ran and failed |
| **not run** | it was wanted and did not run (no tree, a failed build): never counted as passed |
| **deferred** | this level leaves it for a later one; it is recorded as owed |
| **invalidated** | a source file changed while the run was in progress: the run proves nothing |

- **Reuse.** A test's result is evidence for the exact inputs it ran on: every file in its closure, its
  component's files, the build files, and the leg (compiler, configuration, options). The same test on the same
  leg with the same fingerprint is not run again. One changed byte in one input changes the fingerprint, so
  nothing stale can be reused and nothing has to be remembered. A later failure on the same inputs takes the
  earlier pass back.
- **Owed.** `verify.py status` lists what each branch owes. A run at or above the owed level settles it.
- **Landing.** `verify.py land` prints `LAND OK: <commit>` when level 4 evidence exists for exactly the code
  being landed - found in the ledger, or made by running what is missing - and `LAND REFUSED` otherwise.
  Documents changed on top of a verified commit change no fingerprint of code, so they land on level 0.

## 7. The machine

The number of build and test jobs is decided at each run from what the machine is doing: the share of processor
time in use, the memory free, other builds and tests running. Processors named in the ledger's `machine.json`
(`verify.py machine --avoid 8,9`) are left out for the run and for everything it starts. Level 4 runs its tests
one at a time, as the gate always has; the lower levels run a few at once. A test that fails while other work is
running is run once more alone before it is called a failure, and the report says so when it then passes; when a
test fails, the hardware-error log is read for the time of the run.

## 8. Commands

    python scripts/verify.py init --root %LOCALAPPDATA%\keel-build-<session>   once per worktree
    python scripts/verify.py plan                 what the work in hand needs, and why (runs nothing)
    python scripts/verify.py run                  verify the work in hand
    python scripts/verify.py plan --for land      what a landing of this branch needs
    python scripts/verify.py land                 verify for landing; ends LAND OK or LAND REFUSED
    python scripts/verify.py run --for release    level 5
    python scripts/verify.py status               the last runs, and what is owed
    python scripts/verify.py replay <commit>...   what past commits would have needed

`scripts/four_legs.ps1` is unchanged and remains what it was: every target and every test on four legs in a
worktree of its own. It is one way to carry out level 4 over everything; it is no longer the default answer.

## 9. In another project

    python <keel>\scripts\verify.py --repo <the project's source tree> init --root <its build trees>

The project describes itself in `.keel-verify.json` at its root (Keel's own is `tools/verify/project.json`): the
trusted base, its legs (build directory and configuration each), the development leg, an environment script if
its tools need one, the static checks, and its extras as command lines - a native window gate, a validator, a
render comparison. An extra's result is evidence for the code it ran on and is reused until the code changes.
What the owner's standing rules make mandatory for a product (the window rules of 2026-10-29 above all) stays
mandatory: an extra is where such a gate is declared, not a way around it.

## 10. What this does not do

- It does not see a file a program reads at run time from outside its own component, unless the project says so.
- Its first level 4 in a worktree builds that worktree's Release trees, which routine work never touched.
- It does not change any product's own gate script. Each is its owning session's.
- A shared compiler cache and precompiled headers were considered and not adopted: building is 9 % of a gate.
- Tests at level 4 still run one at a time. Running them in parallel was not adopted: some wait on threads.
