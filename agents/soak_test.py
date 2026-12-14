"""L12 Sustained Stability, Frame-Time Variance, and VRAM Leak Soak Test."""

from __future__ import annotations

import argparse
import csv
import json
import subprocess
import sys
from pathlib import Path

from agents.benchmark_runner import DEFAULT_EXE, RESULTS_DIR


def analyze_soak(csv_path: Path, summary_path: Path) -> dict:
    summary = json.loads(summary_path.read_text(encoding="utf-8"))
    with csv_path.open("r", encoding="utf-8") as f:
        rows = list(csv.DictReader(f))

    vrams = [float(r["local_vram_mb"]) for r in rows]
    fms = [float(r["frame_ms"]) for r in rows]
    n = len(rows)
    first_q = vrams[: max(1, n // 4)]
    last_q = vrams[max(0, n - n // 4):]
    vram_drift_mb = (sum(last_q) / len(last_q)) - (sum(first_q) / len(first_q))

    first_fm = sum(fms[: max(1, n // 4)]) / max(1, n // 4)
    last_fm = sum(fms[max(0, n - n // 4):]) / max(1, len(fms[max(0, n - n // 4):]))
    frametime_drift_ms = last_fm - first_fm

    return {
        "frames_measured": n,
        "avg_rendered_fps": summary["metrics"]["avg_rendered_fps"],
        "one_percent_low_fps": summary["metrics"]["one_percent_low_fps"],
        "p99_frame_ms": summary["metrics"]["p99_frame_ms"],
        "max_frame_ms": summary["metrics"]["max_frame_ms"],
        "peak_local_vram_mb": summary["metrics"]["peak_local_vram_mb"],
        "vram_drift_mb": round(vram_drift_mb, 3),
        "frametime_drift_ms": round(frametime_drift_ms, 3),
        "vram_leak_detected": abs(vram_drift_mb) > 5.0,
    }


def main() -> int:
    parser = argparse.ArgumentParser(description="M4ST XBridge L12 Soak Test")
    parser.add_argument("--exe", type=Path, default=DEFAULT_EXE)
    parser.add_argument("--frames", type=int, default=1500)
    parser.add_argument("--draws", type=int, default=800)
    parser.add_argument("--alu", type=int, default=256)
    args = parser.parse_args()

    if not args.exe.exists():
        print(f"Executable not found: {args.exe}", file=sys.stderr)
        return 1

    RESULTS_DIR.mkdir(parents=True, exist_ok=True)
    out_json = RESULTS_DIR / "l12_soak.json"
    out_csv = RESULTS_DIR / "l12_soak.csv"

    proc = subprocess.run([
        str(args.exe),
        "--width", "1920", "--height", "1080",
        "--scale", "0.67",
        "--frames", str(args.frames),
        "--warmup", "30",
        "--draws", str(args.draws),
        "--alu", str(args.alu),
        "--upscaler", "fsr3",
        "--adaptive",
        "--directstorage-mb", "32",
        "--output-json", str(out_json),
        "--output-csv", str(out_csv),
    ], capture_output=True, text=True, check=False)

    if proc.returncode != 0:
        print(proc.stderr or proc.stdout, file=sys.stderr)
        return proc.returncode

    report = analyze_soak(out_csv, out_json)
    (RESULTS_DIR / "l12_soak_report.json").write_text(json.dumps(report, indent=2), encoding="utf-8")
    print(json.dumps(report, indent=2))
    return 1 if report["vram_leak_detected"] else 0


if __name__ == "__main__":
    raise SystemExit(main())
