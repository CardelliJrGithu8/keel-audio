#!/usr/bin/env python3
"""Adaptive verification: verify a change at the lowest level that is enough for it (docs/VERIFICATION.md).

    python scripts/verify.py plan            what would be verified for the work in hand, and why
    python scripts/verify.py run             verify it
    python scripts/verify.py land            what a landing on the shared branch needs, reusing what is proved
    python scripts/verify.py status          the last runs and what is owed

The code is tools/verify/keelverify; this file only finds it, so that another project can run it by path:

    python <keel>/scripts/verify.py --repo <its source tree> plan
"""
import os
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "tools", "verify"))

from keelverify import cli  # noqa: E402

if __name__ == "__main__":
    sys.exit(cli.main())
