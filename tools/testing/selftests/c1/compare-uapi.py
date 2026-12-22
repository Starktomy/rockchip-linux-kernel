#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0
"""Compare a board and a virt run of the same full C1 device probe."""

import argparse
import json
import re
from pathlib import Path


def parse(path):
    log = path.read_text()
    hashes = re.findall(r"^([a-f0-9]{64})  (?:.*/)?c1-uapi$", log, re.M)
    if len(hashes) != 1 or log.count("C1-UAPI-PASS") != 1 or "C1-FAIL" in log:
        raise SystemExit(f"{path}: need one hashed, successful c1-uapi run")
    block = log.split("C1-UAPI-PASS")[0].splitlines()
    checks = [s for s in block if s.startswith("C1-OK ") and
              not s.startswith(("C1-OK global SELinux", "C1-OK page pool:"))]
    observations = dict(re.findall(r"^C1-OBS (ION mask=[123] cached=[01]) "
                                   r"initially_zero=([01])$", log, re.M))
    if (len(set(checks)) != 17 or len(checks) != 17 or len(observations) != 6 or
            not any(s.startswith("C1-OK input: 30 pairs,") for s in checks)):
        raise SystemExit(f"{path}: incomplete full C1 device coverage")
    return hashes[0], checks, observations


def main():
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("board", type=Path)
    cli.add_argument("candidate", type=Path)
    args = cli.parse_args()
    original, board, stock = parse(args.board)
    digest, guest, candidate = parse(args.candidate)
    if original != digest:
        raise SystemExit("Probe binaries differ")
    differences = {
        k: {"board": int(stock[k]), "candidate": int(candidate[k])}
        for k in sorted(stock) if stock[k] != candidate[k]
    }
    print(json.dumps(dict(probeSHA256=digest, commonChecks=len(set(board) & set(guest)),
                          boardOnly=sorted(set(board) - set(guest)),
                          candidateOnly=sorted(set(guest) - set(board)),
                          ionInitiallyZeroDifferences=differences), indent=2))
    if set(board) != set(guest) or "0" in candidate.values():
        raise SystemExit("Common device checks or candidate zeroing failed")


if __name__ == "__main__":
    main()
