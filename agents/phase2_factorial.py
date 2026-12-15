"""M4ST XBridge Phase II: Controlled Factorial A/B & PresentMon Validation Suite."""

from __future__ import annotations

import argparse
import json
import subprocess
import sys
from pathlib import Path
from typing import Any

from agents.benchmark_runner import DEFAULT_EXE, RESULTS_DIR
from agents.presentmon_capture import run_with_presentmon


COMMON_OW = [
    "--scene", "openworld",
    "--width", "1920",
    "--height", "1080",
    "--instances", "8192",
    "--working-set-mb", "3600",
    "--camera-speed", "2.0",
    "--alu", "700",
    "--compute-iters", "512",
    "--frames", "90",
    "--warmup", "20",
]


def run_headless(name: str, exe: Path, extra_args: list[str]) -> dict[str, Any]:
    RESULTS_DIR.mkdir(parents=True, exist_ok=True)
    out_json = RESULTS_DIR / f"{name}.json"
    out_csv = RESULTS_DIR / f"{name}.csv"
    cmd = [
        str(exe),
        *COMMON_OW,
        "--output-json", str(out_json),
        "--output-csv", str(out_csv),
        *extra_args,
    ]
    proc = subprocess.run(cmd, capture_output=True, text=True, check=False)
    if proc.returncode != 0:
        raise RuntimeError(f"{name} failed ({proc.returncode}): {proc.stderr or proc.stdout}")
    return json.loads(out_json.read_text(encoding="utf-8"))


def run_windowed_pm(name: str, exe: Path, extra_args: list[str]) -> dict[str, Any]:
    return run_with_presentmon(
        name,
        exe,
        [*COMMON_OW, *extra_args],
    )


def summarize_headless(tag: str, data: dict[str, Any], baseline_fps: float | None = None) -> dict[str, Any]:
    m = data["metrics"]
    w = data["workload"]
    delta = ((m["avg_rendered_fps"] - baseline_fps) / baseline_fps * 100.0) if baseline_fps else 0.0
    return {
        "name": tag,
        "mode": "headless",
        "render_scale": w["final_render_scale"],
        "avg_rendered_fps": m["avg_rendered_fps"],
        "one_percent_low_fps": m["one_percent_low_fps"],
        "avg_frame_ms": m["avg_frame_ms"],
        "p99_frame_ms": m["p99_frame_ms"],
        "avg_cpu_record_ms": m.get("avg_cpu_record_ms", 0.0),
        "avg_gpu_wait_ms": m.get("avg_gpu_wait_ms", 0.0),
        "active_draws_avg": m.get("active_draws_avg", 0),
        "peak_local_vram_mb": m["peak_local_vram_mb"],
        "peak_non_local_vram_mb": m.get("peak_non_local_vram_mb", 0.0),
        "transient_vram_saved_mb": m.get("transient_vram_saved_mb", 0.0),
        "directstorage_gbps": m.get("directstorage_gbps", 0.0),
        "avg_gpu_edge_temp_c": m.get("avg_gpu_edge_temp_c", 0.0),
        "peak_gpu_hotspot_temp_c": m.get("peak_gpu_hotspot_temp_c", 0.0),
        "avg_gpu_clock_mhz": m.get("avg_gpu_clock_mhz", 0.0),
        "avg_gpu_power_w": m.get("avg_gpu_power_w", 0.0),
        "delta_vs_A_pct": round(delta, 2),
    }


def main() -> int:
    parser = argparse.ArgumentParser(description="Run Phase II controlled open-world factorial matrix")
    parser.add_argument("--exe", type=Path, default=DEFAULT_EXE)
    args = parser.parse_args()
    if not args.exe.exists():
        print(f"Missing executable: {args.exe}", file=sys.stderr)
        return 1

    results: dict[str, Any] = {"headless_factorial": [], "windowed_presentmon": {}}

    experiments: list[tuple[str, list[str]]] = [
        ("p2_A_baseline_native", ["--scale", "1.0", "--vrs", "1x1", "--mip-streaming", "naive", "--decomp", "none", "--compute-mode", "serial", "--upscaler", "cas"]),
        ("p2_B_gpu_cull_only", ["--scale", "1.0", "--vrs", "1x1", "--mip-streaming", "naive", "--decomp", "none", "--compute-mode", "serial", "--upscaler", "cas", "--gpu-cull"]),
        ("p2_C_residency_gdeflate_alias", ["--scale", "1.0", "--vrs", "1x1", "--mip-streaming", "sampler-feedback", "--decomp", "gdeflate-gpu", "--compute-mode", "serial", "--upscaler", "cas", "--transient-alias"]),
        ("p2_D_vrs_adaptive_sri_only", ["--scale", "1.0", "--vrs", "adaptive-sri", "--mip-streaming", "naive", "--decomp", "none", "--compute-mode", "serial", "--upscaler", "cas"]),
        ("p2_E_gpu_cull_plus_async", ["--scale", "1.0", "--vrs", "1x1", "--mip-streaming", "naive", "--decomp", "none", "--compute-mode", "async", "--upscaler", "cas", "--gpu-cull"]),
        ("p2_F1_stack_gdeflate_gpu", ["--scale", "0.67", "--upscaler", "fsr3", "--gpu-cull", "--transient-alias", "--vrs", "adaptive-sri", "--mip-streaming", "sampler-feedback", "--decomp", "gdeflate-gpu", "--compute-mode", "async", "--predictive-ctrl"]),
        ("p2_F2_stack_gdeflate_cpu", ["--scale", "0.67", "--upscaler", "fsr3", "--gpu-cull", "--transient-alias", "--vrs", "adaptive-sri", "--mip-streaming", "sampler-feedback", "--decomp", "gdeflate-cpu", "--compute-mode", "async", "--predictive-ctrl"]),
        ("p2_F3_stack_dxr_shadows", ["--scale", "0.67", "--upscaler", "fsr3", "--gpu-cull", "--transient-alias", "--vrs", "adaptive-sri", "--mip-streaming", "sampler-feedback", "--decomp", "gdeflate-gpu", "--compute-mode", "async", "--predictive-ctrl", "--dxr-shadows"]),
    ]

    baseline_fps: float | None = None
    for name, extra in experiments:
        print(f"[Factorial] Running {name} ...", flush=True)
        raw = run_headless(name, args.exe, extra)
        if baseline_fps is None:
            baseline_fps = raw["metrics"]["avg_rendered_fps"]
        row = summarize_headless(name, raw, baseline_fps)
        results["headless_factorial"].append(row)
        print(f"  -> {row['avg_rendered_fps']:.2f} FPS (1%={row['one_percent_low_fps']:.2f}, VRAM={row['peak_local_vram_mb']:.1f}MB, NonLocal={row['peak_non_local_vram_mb']:.1f}MB)", flush=True)

    pm_configs: list[tuple[str, list[str]]] = [
        ("p2_G_win_opt_no_fg", ["--scale", "0.67", "--upscaler", "fsr3", "--gpu-cull", "--transient-alias", "--vrs", "adaptive-sri", "--mip-streaming", "sampler-feedback", "--decomp", "gdeflate-gpu", "--compute-mode", "async", "--predictive-ctrl"]),
        ("p2_H_win_opt_with_fg", ["--scale", "0.67", "--upscaler", "fsr3", "--frame-gen", "--gpu-cull", "--transient-alias", "--vrs", "adaptive-sri", "--mip-streaming", "sampler-feedback", "--decomp", "gdeflate-gpu", "--compute-mode", "async", "--predictive-ctrl"]),
        ("p2_I_win_dxr_with_fg", ["--scale", "0.67", "--upscaler", "fsr3", "--frame-gen", "--gpu-cull", "--transient-alias", "--vrs", "adaptive-sri", "--mip-streaming", "sampler-feedback", "--decomp", "gdeflate-gpu", "--compute-mode", "async", "--predictive-ctrl", "--dxr-shadows"]),
    ]
    for name, extra in pm_configs:
        print(f"[Windowed] Running {name} ...", flush=True)
        results["windowed_presentmon"][name] = run_windowed_pm(name, args.exe, extra)
        pm = results["windowed_presentmon"][name]["presentmon_etw"]
        xm = results["windowed_presentmon"][name]["xbridge_metrics"]
        disp = pm.get("etw_displayed_fps") or xm.get("avg_displayed_fps", 0.0)
        print(f"  -> Rendered={xm['avg_rendered_fps']:.2f} FPS | 1%={xm['one_percent_low_fps']:.2f} | Displayed={disp:.2f} FPS | VRAM={xm['peak_local_vram_mb']:.1f}MB", flush=True)

    out_summary = RESULTS_DIR / "phase2_factorial_summary.json"
    out_summary.write_text(json.dumps(results, indent=2), encoding="utf-8")
    print(f"\nSaved Phase II factorial summary: {out_summary}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
