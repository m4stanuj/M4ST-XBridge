"""M4ST XBridge Phase II: Extended Open-World Gameplay-Like Stability & Thermal Soak Test."""

from __future__ import annotations

import argparse
import csv
import json
import sys
from pathlib import Path

from agents.benchmark_runner import DEFAULT_EXE, RESULTS_DIR
from agents.presentmon_capture import run_with_presentmon


def analyze_csv(csv_path: Path) -> dict:
    with csv_path.open("r", encoding="utf-8") as f:
        rows = list(csv.DictReader(f))
    if not rows:
        return {"error": "empty CSV"}
    vrams = [float(r["local_vram_mb"]) for r in rows]
    fms = [float(r["frame_ms"]) for r in rows]
    n = len(rows)
    q = max(1, n // 4)
    vram_drift = (sum(vrams[-q:]) / q) - (sum(vrams[:q]) / q)
    fm_drift = (sum(fms[-q:]) / q) - (sum(fms[:q]) / q)
    return {
        "frames_csv": n,
        "vram_q1_mb": round(sum(vrams[:q]) / q, 2),
        "vram_q4_mb": round(sum(vrams[-q:]) / q, 2),
        "vram_drift_mb": round(vram_drift, 3),
        "frametime_q1_ms": round(sum(fms[:q]) / q, 3),
        "frametime_q4_ms": round(sum(fms[-q:]) / q, 3),
        "frametime_drift_ms": round(fm_drift, 3),
        "vram_leak_detected": abs(vram_drift) > 10.0,
    }


def main() -> int:
    parser = argparse.ArgumentParser(description="Run Phase II Open-World Extended Soak with PresentMon + ADL")
    parser.add_argument("--exe", type=Path, default=DEFAULT_EXE)
    parser.add_argument("--frames", type=int, default=3000)
    args = parser.parse_args()
    if not args.exe.exists():
        print(f"Missing executable: {args.exe}", file=sys.stderr)
        return 1

    RESULTS_DIR.mkdir(parents=True, exist_ok=True)
    soak_csv = RESULTS_DIR / "phase2_soak_frames.csv"

    res = run_with_presentmon(
        "phase2_soak",
        args.exe,
        [
            "--scene", "openworld",
            "--width", "1920",
            "--height", "1080",
            "--scale", "0.67",
            "--instances", "8192",
            "--working-set-mb", "3600",
            "--camera-speed", "2.2",
            "--alu", "700",
            "--compute-mode", "async",
            "--compute-iters", "512",
            "--upscaler", "fsr3",
            "--frame-gen",
            "--gpu-cull",
            "--transient-alias",
            "--vrs", "adaptive-sri",
            "--mip-streaming", "sampler-feedback",
            "--decomp", "gdeflate-gpu",
            "--predictive-ctrl",
            "--frames", str(args.frames),
            "--warmup", "60",
            "--output-csv", str(soak_csv),
        ],
    )
    res["drift_analysis"] = analyze_csv(soak_csv)
    out = RESULTS_DIR / "phase2_soak_report.json"
    out.write_text(json.dumps(res, indent=2), encoding="utf-8")
    print(json.dumps(res, indent=2))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
