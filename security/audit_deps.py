"""Supply-chain and license compliance audit for M4ST-XBridge."""

from __future__ import annotations

import json
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
MANIFEST_PATH = ROOT / "third_party" / "MANIFEST.json"

FORBIDDEN_ADOPTED_LICENSES = ("GPL", "AGPL", "LGPL", "UNLICENSED")
ALLOWED_ADOPTED_STATUSES = {"ADOPTED", "PLANNED_ADOPT", "ADOPT_TEST_TARGET"}


def audit_manifest(path: Path = MANIFEST_PATH) -> list[str]:
    """Return list of policy violation strings (empty means compliant)."""
    data = json.loads(path.read_text(encoding="utf-8"))
    violations: list[str] = []

    for dep in data.get("dependencies", []):
        name = dep.get("name", "<unknown>")
        status = dep.get("status", "")
        lic = dep.get("license", "").upper()

        if status == "ADOPTED":
            if not dep.get("pinned_commit") and not dep.get("pinned_tag"):
                violations.append(f"{name}: ADOPTED dependency must pin commit or tag")
            for bad in FORBIDDEN_ADOPTED_LICENSES:
                if bad in lic:
                    violations.append(f"{name}: ADOPTED dependency has disallowed license '{dep.get('license')}'")

        if status in ALLOWED_ADOPTED_STATUSES and "UNLICENSED" in lic:
            violations.append(f"{name}: Unlicensed dependency cannot have status '{status}'")

    return violations


def main() -> int:
    violations = audit_manifest()
    if violations:
        for v in violations:
            print(f"[SECURITY VIOLATION] {v}", file=sys.stderr)
        return 1
    print("Supply-chain & license audit PASSED (0 violations).")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
