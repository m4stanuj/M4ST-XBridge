"""M4ST XBridge Automated Benchmark & Regression Verification Harness."""

from __future__ import annotations

import argparse
import json
import subprocess
import sys
from pathlib import Path
from typing import Any

ROOT = Path(__file__).resolve().parent.parent
DEFAULT_EXE = ROOT / "build" / "release" / "xbridge_bench.exe"
RESULTS_DIR = ROOT / "benchmarks" / "results"


def run_benchmark(
    exe: Path,
    name: str,
    width: int = 1920,
    height: int = 1080,
    scale: float = 1.0,
    frames: int = 90,
    warmup: int = 15,
    draws: int = 800,
    alu: int = 600,
    vram_alloc_mb: int = 0,
    adaptive: bool = False,
    windowed: bool = False,
) -> dict[str, Any]:
    """Execute xbridge_bench.exe with reproducible flags and return parsed JSON summary."""
    RESULTS_DIR.mkdir(parents=True, exist_ok=True)
    json_path = RESULTS_DIR / f"{name}.json"
    csv_path = RESULTS_DIR / f"{name}.csv"

    cmd = [
        str(exe),
        "--width", str(width),
        "--height", str(height),
        "--scale", str(scale),
        "--frames", str(frames),
        "--warmup", str(warmup),
        "--draws", str(draws),
        "--alu", str(alu),
        "--vram-alloc-mb", str(vram_alloc_mb),
        "--output-json", str(json_path),
        "--output-csv", str(csv_path),
    ]
    if adaptive:
        cmd.append("--adaptive")
    if windowed:
        cmd.append("--windowed")

    proc = subprocess.run(cmd, capture_output=True, text=True, check=False)
    if proc.returncode != 0:
        raise RuntimeError(f"Benchmark '{name}' failed ({proc.returncode}): {proc.stderr or proc.stdout}")

    return json.loads(json_path.read_text(encoding="utf-8"))


def compare_against_baseline(baseline: dict[str, Any], candidate: dict[str, Any]) -> dict[str, Any]:
    """Compute deltas between candidate and baseline runs, keeping rendered vs displayed FPS separate."""
    bm = baseline["metrics"]
    cm = candidate["metrics"]
    fps_delta_pct = ((cm["avg_rendered_fps"] - bm["avg_rendered_fps"]) / max(bm["avg_rendered_fps"], 1e-6)) * 100.0
    p1_delta_pct = (
        (cm["one_percent_low_fps"] - bm["one_percent_low_fps"]) / max(bm["one_percent_low_fps"], 1e-6)
    ) * 100.0
    frametime_delta_ms = cm["avg_frame_ms"] - bm["avg_frame_ms"]
    vram_delta_mb = cm["peak_local_vram_mb"] - bm["peak_local_vram_mb"]

    return {
        "baseline_fps": bm["avg_rendered_fps"],
        "candidate_fps": cm["avg_rendered_fps"],
        "fps_delta_pct": round(fps_delta_pct, 2),
        "one_pct_low_delta_pct": round(p1_delta_pct, 2),
        "avg_frame_ms_delta": round(frametime_delta_ms, 3),
        "vram_delta_mb": round(vram_delta_mb, 2),
        "candidate_final_scale": candidate["workload"]["final_render_scale"],
        "frame_gen_active": cm["frame_generation_active"],
        "candidate_displayed_fps": cm["avg_displayed_fps"],
    }


def main() -> int:
    parser = argparse.ArgumentParser(description="M4ST XBridge Experiment Runner")
    parser.add_argument("--exe", type=Path, default=DEFAULT_EXE)
    parser.add_argument("--draws", type=int, default=800)
    parser.add_argument("--alu", type=int, default=600)
    parser.add_argument("--frames", type=int, default=90)
    args = parser.parse_args()

    if not args.exe.exists():
        print(f"Executable not found: {args.exe}", file=sys.stderr)
        return 1

    base = run_benchmark(
        args.exe,
        "exp_heavy_native_1080p",
        draws=args.draws,
        alu=args.alu,
        frames=args.frames,
        scale=1.0,
        adaptive=False,
    )
    drs = run_benchmark(
        args.exe, "exp_heavy_adaptive_drs", draws=args.draws, alu=args.alu, frames=args.frames, scale=1.0, adaptive=True
    )
    vram_stress = run_benchmark(
        args.exe,
        "exp_vram_pressure_3000mb",
        draws=args.draws,
        alu=256,
        frames=60,
        scale=1.0,
        vram_alloc_mb=3000,
        adaptive=True,
    )

    cmp_drs = compare_against_baseline(base, drs)
    print(json.dumps({
        "native_1080p": base["metrics"],
        "adaptive_drs": drs["metrics"],
        "drs_vs_native": cmp_drs,
        "vram_stress_3000mb": {
            "peak_local_vram_mb": vram_stress["metrics"]["peak_local_vram_mb"],
            "local_vram_budget_mb": vram_stress["metrics"]["local_vram_budget_mb"],
            "final_render_scale": vram_stress["workload"]["final_render_scale"],
            "avg_rendered_fps": vram_stress["metrics"]["avg_rendered_fps"],
        },
    }, indent=2))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
