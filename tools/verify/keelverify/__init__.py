"""Adaptive verification for a CMake + Ninja source tree (docs/VERIFICATION.md).

The pieces, each small enough to test on its own:

    graph     what the build system knows: which files each test program is made from
    changes   what git knows: which files changed against a base, and what kind of change each is
    policy    the levels 0 to 5, and which is the lowest that is enough for a change
    ledger    the evidence: what passed, on which inputs, how long it took, and what is owed
    governor  the machine: how many jobs it can take now, and which processors to stay off
    runner    builds and runs what the plan names, one leg at a time
    cli       plan / run / land / status / debt

Standard library only. Nothing here knows about Keel beyond docs/VERIFICATION.md's table of paths.
"""

__all__ = ["graph", "changes", "policy", "ledger", "governor", "runner", "cli"]
