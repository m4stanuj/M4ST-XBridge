"""PresentMon v2.6.1 ETW capture wrapper separating Rendered vs Displayed (FG) FPS."""

from __future__ import annotations

import argparse
import csv
import json
import statistics
import subprocess
import time
from pathlib import Path
from typing import Any

ROOT = Path(__file__).resolve().parent.parent
DEFAULT_EXE = ROOT / "build" / "release" / "xbridge_bench.exe"
RESULTS_DIR = ROOT / "benchmarks" / "results"


def parse_presentmon_csv(csv_path: Path) -> dict[str, Any]:
    """Parse PresentMon v2 (--v2_metrics) CSV into Presented/Displayed FPS and GPU Busy metrics."""
    with csv_path.open("r", encoding="utf-8", errors="replace") as f:
        rows = list(csv.DictReader(f))
    if not rows:
        return {"rows": 0, "error": "No PresentMon rows captured"}

    frame_times_ms: list[float] = []
    gpu_busy_ms: list[float] = []
    display_lat_ms: list[float] = []
    frame_types: dict[str, int] = {}
    displayed_count = 0
    dropped_count = 0

    for r in rows:
        ft = r.get("FrameType") or r.get("frameType") or "Unknown"
        frame_types[ft] = frame_types.get(ft, 0) + 1

        ft_val = r.get("FrameTime") or r.get("MsBetweenPresents")
        if ft_val and ft_val != "NA":
            try:
                v = float(ft_val)
                if v > 0:
                    frame_times_ms.append(v)
            except ValueError:
                pass

        gb_val = r.get("GPUBusy")
        if gb_val and gb_val != "NA":
            try:
                gpu_busy_ms.append(float(gb_val))
            except ValueError:
                pass

        dl_val = r.get("DisplayLatency")
        if dl_val and dl_val != "NA":
            try:
                display_lat_ms.append(float(dl_val))
            except ValueError:
                pass

        dt = r.get("DisplayedTime")
        if dt is not None and dt != "NA" and dt != "":
            displayed_count += 1
        else:
            dropped_count += 1

    # Exclude first partial frame if present; compute average presented/displayed rate from FrameTime.
    trimmed_ft = frame_times_ms[2:] if len(frame_times_ms) > 4 else frame_times_ms
    avg_ft_ms = statistics.mean(trimmed_ft) if trimmed_ft else 0.0
    avg_gpu_busy = statistics.mean(gpu_busy_ms) if gpu_busy_ms else 0.0
    avg_disp_lat = statistics.mean(display_lat_ms) if display_lat_ms else 0.0
    displayed_ratio = displayed_count / max(len(rows), 1)
    etw_present_fps = (1000.0 / avg_ft_ms) if avg_ft_ms > 0 else 0.0

    return {
        "rows": len(rows),
        "displayed_frames": displayed_count,
        "dropped_or_non_displayed": dropped_count,
        "avg_etw_frame_time_ms": round(avg_ft_ms, 3),
        "etw_presented_fps": round(etw_present_fps, 2),
        "etw_displayed_fps": round(etw_present_fps * displayed_ratio, 2),
        "avg_gpu_busy_ms": round(avg_gpu_busy, 3),
        "avg_display_latency_ms": round(avg_disp_lat, 3),
        "frame_types": frame_types,
    }


def run_with_presentmon(
    name: str,
    exe: Path,
    extra_args: list[str],
) -> dict[str, Any]:
    RESULTS_DIR.mkdir(parents=True, exist_ok=True)
    pm_csv = RESULTS_DIR / f"{name}_presentmon.csv"
    bench_json = RESULTS_DIR / f"{name}_summary.json"
    if pm_csv.exists():
        pm_csv.unlink()

    pm_cmd = [
        "presentmon",
        "--process_name", exe.name,
        "--v2_metrics",
        "--track_frame_type",
        "--no_console_stats",
        "--stop_existing_session",
        "--session_name", "XBridgePM",
        "--output_file", str(pm_csv),
    ]
    pm_proc = subprocess.Popen(pm_cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
    time.sleep(1.0)

    bench_cmd = [str(exe), "--windowed", "--output-json", str(bench_json), *extra_args]
    bench_proc = subprocess.run(bench_cmd, capture_output=True, text=True, check=False)

    time.sleep(0.5)
    subprocess.run(
        ["presentmon", "--session_name", "XBridgePM", "--terminate_existing_session"],
        capture_output=True,
        check=False,
    )
    pm_out, pm_err = pm_proc.communicate(timeout=10)

    if bench_proc.returncode != 0:
        raise RuntimeError(f"xbridge_bench failed ({bench_proc.returncode}): {bench_proc.stderr or bench_proc.stdout}")

    summary = json.loads(bench_json.read_text(encoding="utf-8"))
    pm_stats = (
        parse_presentmon_csv(pm_csv)
        if pm_csv.exists()
        else {"error": f"PresentMon CSV missing: {pm_err or pm_out}"}
    )
    return {
        "xbridge_metrics": summary["metrics"],
        "presentmon_etw": pm_stats,
    }


def main() -> int:
    parser = argparse.ArgumentParser(description="Capture xbridge_bench with PresentMon v2.6.1")
    parser.add_argument("--exe", type=Path, default=DEFAULT_EXE)
    args = parser.parse_args()

    no_fg = run_with_presentmon(
        "pm_fsr3_no_fg",
        args.exe,
        [
            "--width", "1920", "--height", "1080", "--scale", "0.67",
            "--frames", "120", "--warmup", "20", "--draws", "800", "--alu", "550", "--upscaler", "fsr3",
        ],
    )
    with_fg = run_with_presentmon(
        "pm_fsr3_with_fg",
        args.exe,
        [
            "--width", "1920", "--height", "1080", "--scale", "0.67",
            "--frames", "120", "--warmup", "20", "--draws", "800", "--alu", "550",
            "--upscaler", "fsr3", "--frame-gen",
        ],
    )
    print(json.dumps({"fsr3_no_fg": no_fg, "fsr3_with_fg": with_fg}, indent=2))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
