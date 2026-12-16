"""M4ST-XBridge agent and benchmark orchestration scripts.

Run scripts as modules from the repository root so package imports resolve cleanly:
    python -m agents.benchmark_runner
    python -m agents.autotuner
    python -m agents.soak_test
"""

from __future__ import annotations

import sys
from pathlib import Path

_REPO_ROOT = str(Path(__file__).resolve().parent.parent)
if _REPO_ROOT not in sys.path:
    sys.path.insert(0, _REPO_ROOT)
