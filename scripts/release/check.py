#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Check a local release manifest and both signatures with the existing packager.

  python3 scripts/release/check.py ARCHIVE --ed25519-public FILE --mldsa65-public FILE

This calls packaging/bundle.py verify. Both public keys are required. One
algorithm alone is never accepted. Keys stay outside the repository. The
engine does not sign a bundle.
"""
import argparse
from pathlib import Path
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[2]
PACKAGER = ROOT / "packaging" / "bundle.py"


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("archive")
    parser.add_argument("--manifest", help="default: ARCHIVE.sha256")
    parser.add_argument("--ed25519-public", required=True, metavar="FILE")
    parser.add_argument("--mldsa65-public", required=True, metavar="FILE")
    parser.add_argument("--openssl", default="openssl", help="OpenSSL program, 3.5 or later")
    args = parser.parse_args()
    if not args.ed25519_public or not args.mldsa65_public:
        print("check.py: give both public keys. One signature alone is never accepted", file=sys.stderr)
        return 1
    command = [sys.executable, "-B", str(PACKAGER), "verify", args.archive,
               "--openssl", args.openssl,
               "--ed25519-public", args.ed25519_public,
               "--mldsa65-public", args.mldsa65_public]
    if args.manifest:
        command.extend(["--manifest", args.manifest])
    result = subprocess.run(command)
    return result.returncode


if __name__ == "__main__":
    sys.exit(main())
