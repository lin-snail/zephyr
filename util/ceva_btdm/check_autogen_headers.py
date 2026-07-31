#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Audit CEVA generated register headers used by the BTDM controller drop."""

from __future__ import annotations

import argparse
import json
import os
import re
import sys
from pathlib import Path

DEFAULT_OVERLAY = "modules/hal_ceva_btdm/controller/include/autogen"
INCLUDE_RE = re.compile(
    rb'^\s*#\s*include\s+"(_?reg_(?:em(?:_[a-z0-9]+)*|btcore(?:_[a-z0-9]+)*|blecore|ipcore)\.h)"',
    re.MULTILINE,
)


def find_repo_root(start: Path) -> Path:
    for cand in (start.resolve(), *start.resolve().parents):
        if (cand / ".git").exists() or (cand / "west.yml").exists():
            return cand
    return start.resolve()


def default_vendor(repo: Path) -> Path:
    root = os.environ.get("CEVA_BT52_ROOT")
    if root:
        return Path(root) / "rw-btdm-blehost-sw-v11_0_3/src"
    return repo.parent / "CEVA_BT5.2/rw-btdm-blehost-sw-v11_0_3/src"


def collect_referenced(vendor_root: Path) -> dict[str, list[Path]]:
    refs: dict[str, list[Path]] = {}
    for src in vendor_root.rglob("*.[ch]"):
        try:
            data = src.read_bytes()
        except OSError:
            continue
        for match in INCLUDE_RE.finditer(data):
            refs.setdefault(match.group(1).decode(), []).append(src)
    return refs


def rel(path: Path, root: Path) -> str:
    try:
        return str(path.relative_to(root))
    except ValueError:
        return str(path)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--vendor", help="CEVA vendor src root")
    parser.add_argument("--overlay", help="autogen overlay dir")
    parser.add_argument("--json", action="store_true", help="emit JSON")
    args = parser.parse_args()

    repo = find_repo_root(Path(__file__))
    vendor = Path(args.vendor) if args.vendor else default_vendor(repo)
    overlay = Path(args.overlay) if args.overlay else repo / DEFAULT_OVERLAY

    if not vendor.is_dir():
        print(f"vendor root not found: {vendor}", file=sys.stderr)
        return 2
    if not overlay.is_dir():
        print(f"overlay dir not found: {overlay}", file=sys.stderr)
        return 2

    refs = collect_referenced(vendor)
    present = {f.name for f in overlay.glob("_reg_*.h")}
    present |= {f.name for f in overlay.glob("reg_*.h")}
    missing = sorted(name for name in refs if name not in present)

    summary = {
        "vendor_root": rel(vendor, repo),
        "overlay_dir": rel(overlay, repo),
        "referenced": sorted(refs),
        "present": sorted(present),
        "missing": missing,
    }

    if args.json:
        print(json.dumps(summary, indent=2))
    else:
        print(f"vendor src   : {summary['vendor_root']}")
        print(f"overlay dir  : {summary['overlay_dir']}")
        print(f"referenced   : {len(refs)}")
        print(f"present      : {len(present)}")
        print(f"missing      : {len(missing)}")
        for name in missing:
            print(f"  {name}", file=sys.stderr)
            for citer in refs[name][:3]:
                print(f"     - {rel(citer, repo)}", file=sys.stderr)

    return 0 if not missing else 1


if __name__ == "__main__":
    sys.exit(main())
