"""M4ST-XBridge Quickstart Demo.

Summarizes TASK_GRAPH.json milestones, runs the supply-chain/license audit,
and probes the local GPU/D3D12 runtime via xbridge_bench.exe if built.
"""

from __future__ import annotations

import json
import subprocess
import sys
from collections import Counter
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))

from security.audit_deps import audit_manifest  # noqa: E402


def summarize_task_graph(path: Path) -> None:
    """Print a concise summary of milestones in TASK_GRAPH.json."""
    data = json.loads(path.read_text(encoding="utf-8"))
    nodes = data.get("nodes", [])
    counts = Counter(node.get("status", "unknown") for node in nodes)
    print("=== M4ST-XBridge Task Graph ===")
    print(f"Project : {data.get('project', 'M4ST-XBridge')} (updated {data.get('updated', 'unknown')})")
    print(f"Milestones: {len(nodes)} total | " + ", ".join(f"{k}={v}" for k, v in sorted(counts.items())))
    for node in nodes:
        print(f"  [{node.get('status', '?').upper()}] {node.get('id')}: {node.get('title')}")


def run_security_audit() -> int:
    """Run third-party manifest supply-chain and license compliance audit."""
    print("\n=== Supply-Chain & License Audit ===")
    violations = audit_manifest()
    if violations:
        for v in violations:
            print(f"[SECURITY VIOLATION] {v}", file=sys.stderr)
        return 1
    print("Supply-chain & license audit PASSED (0 violations).")
    return 0


def run_probe_if_built() -> int:
    """Run xbridge_bench.exe --probe if the binary has been built."""
    print("\n=== Hardware & D3D12 Capability Probe ===")
    candidates = [
        ROOT / "build" / "release" / "xbridge_bench.exe",
        ROOT / "build" / "debug" / "xbridge_bench.exe",
    ]
    exe = next((p for p in candidates if p.exists()), None)
    if exe is None:
        print("xbridge_bench.exe not built yet. Build with: .\\scripts\\build.ps1 -Config Release")
        return 0

    print(f"Running: {exe} --probe")
    proc = subprocess.run([str(exe), "--probe"], capture_output=True, text=True, check=False)
    if proc.stdout:
        print(proc.stdout.strip())
    if proc.stderr:
        print(proc.stderr.strip(), file=sys.stderr)
    return proc.returncode


def main() -> int:
    task_graph = ROOT / "TASK_GRAPH.json"
    if not task_graph.exists():
        print(f"Missing TASK_GRAPH.json at {task_graph}", file=sys.stderr)
        return 1

    summarize_task_graph(task_graph)
    if run_security_audit() != 0:
        return 1
    return run_probe_if_built()


if __name__ == "__main__":
    raise SystemExit(main())
