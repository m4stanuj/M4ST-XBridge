"""L11 Autonomous Multi-Knob Optimization Engine for RX 6500M."""

from __future__ import annotations

import argparse
import json
import sys
from pathlib import Path
from typing import Any

from agents.benchmark_runner import DEFAULT_EXE, RESULTS_DIR, run_benchmark
from agents.presentmon_capture import run_with_presentmon


ROOT = Path(__file__).resolve().parent.parent
PROFILES_DIR = ROOT / "profiles"


def score_candidate(
    metrics: dict[str, Any],
    scale: float,
    vram_budget_mb: float,
    displayed_fps: float,
    target_rendered_fps: float = 30.0,
    target_displayed_fps: float = 60.0,
) -> tuple[bool, float, str]:
    """Multi-objective feasibility + utility score. Rejects VRAM-unsafe or sub-target runs."""
    safe_vram_limit = vram_budget_mb * 0.85
    peak_vram = float(metrics["peak_local_vram_mb"])
    rendered_fps = float(metrics["avg_rendered_fps"])
    low_1pct = float(metrics["one_percent_low_fps"])

    if peak_vram > safe_vram_limit:
        return False, -1e6, f"REJECT: VRAM {peak_vram:.1f} MB exceeds safe limit {safe_vram_limit:.1f} MB"

    feasible = rendered_fps >= target_rendered_fps
    # Reward meeting 30 FPS rendered + 60 FPS displayed + highest render scale + 1% low stability
    score = (
        (1000.0 if feasible else -500.0)
        + min(rendered_fps, 60.0) * 3.0
        + min(low_1pct, 60.0) * 4.0
        + min(displayed_fps, 90.0) * 2.5
        + scale * 150.0
        - (peak_vram / max(vram_budget_mb, 1.0)) * 50.0
    )
    reason = "PASS" if feasible else f"BELOW_TARGET ({rendered_fps:.1f} < {target_rendered_fps:.1f} rendered FPS)"
    return feasible, round(score, 2), reason


def main() -> int:
    parser = argparse.ArgumentParser(description="M4ST XBridge L11 Multi-Knob Autotuner")
    parser.add_argument("--exe", type=Path, default=DEFAULT_EXE)
    parser.add_argument("--draws", type=int, default=800)
    parser.add_argument("--alu", type=int, default=650)
    parser.add_argument("--frames", type=int, default=90)
    args = parser.parse_args()

    if not args.exe.exists():
        print(f"Executable not found: {args.exe}", file=sys.stderr)
        return 1

    # 1. Baseline: Native 1080p CAS, FG off
    baseline = run_benchmark(
        args.exe, "l11_baseline_1080p",
        width=1920, height=1080, scale=1.0, frames=args.frames, warmup=15,
        draws=args.draws, alu=args.alu, adaptive=False, windowed=False,
    )
    vram_budget = float(baseline["metrics"]["local_vram_budget_mb"])

    # 2. Candidate search space (render_scale, upscaler, frame_gen, compute_mode)
    candidates = [
        {"name": "cas_77pct", "scale": 0.77, "upscaler": "cas", "fg": False, "compute": "none"},
        {"name": "fsr3_77pct", "scale": 0.77, "upscaler": "fsr3", "fg": False, "compute": "none"},
        {"name": "fsr4_77pct", "scale": 0.77, "upscaler": "fsr4", "fg": False, "compute": "none"},
        {"name": "fsr3_67pct", "scale": 0.67, "upscaler": "fsr3", "fg": False, "compute": "none"},
        {"name": "fsr3_67pct_fg", "scale": 0.67, "upscaler": "fsr3", "fg": True, "compute": "none"},
    ]

    trials: list[dict[str, Any]] = []
    best: dict[str, Any] | None = None

    for c in candidates:
        if c["fg"]:
            pm_res = run_with_presentmon(
                f"l11_{c['name']}",
                args.exe,
                [
                    "--width", "1920", "--height", "1080",
                    "--scale", str(c["scale"]),
                    "--frames", str(args.frames), "--warmup", "15",
                    "--draws", str(args.draws), "--alu", str(args.alu),
                    "--upscaler", c["upscaler"],
                    "--frame-gen",
                ],
            )
            m = pm_res["xbridge_metrics"]
            displayed_fps = float(pm_res["presentmon_etw"].get("etw_displayed_fps", 0.0))
        else:
            run = run_benchmark(
                args.exe, f"l11_{c['name']}",
                width=1920, height=1080, scale=c["scale"], frames=args.frames, warmup=15,
                draws=args.draws, alu=args.alu, adaptive=False, windowed=False,
            ) if c["upscaler"] == "cas" else None

            if run is None:
                # Call xbridge_bench directly with --upscaler flag
                import subprocess
                out_json = RESULTS_DIR / f"l11_{c['name']}.json"
                proc = subprocess.run([
                    str(args.exe),
                    "--width", "1920", "--height", "1080",
                    "--scale", str(c["scale"]),
                    "--frames", str(args.frames), "--warmup", "15",
                    "--draws", str(args.draws), "--alu", str(args.alu),
                    "--upscaler", c["upscaler"],
                    "--output-json", str(out_json),
                ], capture_output=True, text=True, check=False)
                if proc.returncode != 0:
                    raise RuntimeError(proc.stderr or proc.stdout)
                run = json.loads(out_json.read_text(encoding="utf-8"))
            m = run["metrics"]
            displayed_fps = float(m["avg_rendered_fps"])

        feasible, score, reason = score_candidate(m, c["scale"], vram_budget, displayed_fps)
        record = {
            "candidate": c,
            "feasible": feasible,
            "score": score,
            "reason": reason,
            "avg_rendered_fps": m["avg_rendered_fps"],
            "one_percent_low_fps": m["one_percent_low_fps"],
            "displayed_fps": displayed_fps,
            "peak_local_vram_mb": m["peak_local_vram_mb"],
        }
        trials.append(record)
        if feasible and (best is None or score > best["score"]):
            best = record

    report = {
        "baseline_1080p": {
            "avg_rendered_fps": baseline["metrics"]["avg_rendered_fps"],
            "one_percent_low_fps": baseline["metrics"]["one_percent_low_fps"],
            "peak_local_vram_mb": baseline["metrics"]["peak_local_vram_mb"],
            "vram_budget_mb": vram_budget,
        },
        "trials": trials,
        "selected": best,
    }
    report_path = RESULTS_DIR / "autotune_report.json"
    report_path.write_text(json.dumps(report, indent=2), encoding="utf-8")

    if best is not None:
        base_prof = json.loads((PROFILES_DIR / "rx6500m.json").read_text(encoding="utf-8"))
        base_prof["profile"] = "M4ST-RDNA2-RX6500M-AUTOTUNED"
        base_prof["rendering"]["minimum_render_scale"] = 0.5
        base_prof["rendering"]["recommended_render_scale"] = best["candidate"]["scale"]
        base_prof["rendering"]["upscaling"] = best["candidate"]["upscaler"].upper()
        base_prof["rendering"]["frame_generation"] = best["candidate"]["fg"]
        base_prof["autotune_evidence"] = {
            "baseline_rendered_fps": baseline["metrics"]["avg_rendered_fps"],
            "tuned_rendered_fps": best["avg_rendered_fps"],
            "tuned_displayed_fps": best["displayed_fps"],
            "peak_local_vram_mb": best["peak_local_vram_mb"],
        }
        (PROFILES_DIR / "rx6500m_tuned.json").write_text(json.dumps(base_prof, indent=2), encoding="utf-8")

    print(json.dumps(report, indent=2))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
