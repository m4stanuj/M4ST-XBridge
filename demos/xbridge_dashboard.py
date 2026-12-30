"""M4ST-XBridge Interactive HTML Dashboard Generator.

Runs live RX 6500M/DX12 probes & benchmarks via xbridge_bench.exe (or reads
existing JSON files) and generates a dark-mode HTML dashboard with zero deps.
"""

from __future__ import annotations

import argparse
import html
import json
import subprocess
import webbrowser
from datetime import datetime, timezone
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent


def _run_bench(exe: Path, args: list[str]) -> subprocess.CompletedProcess[str]:
    return subprocess.run([str(exe), *args], capture_output=True, text=True, check=False)


def render_html(probe_text: str, pso_text: str, base_data: dict, ow_data: dict) -> str:
    ad = ow_data.get("adapter", base_data.get("adapter", {}))
    ft = ow_data.get("features", base_data.get("features", {}))
    bm = base_data.get("metrics", {})
    om = ow_data.get("metrics", {})
    wl = ow_data.get("workload", {})

    gpu_name = html.escape(str(ad.get("description", "Unknown DX12 GPU")))
    vram_total = float(ad.get("dedicated_vram_mb", 0.0))
    vram_budget = float(om.get("local_vram_budget_mb", 3444.0))
    vram_peak = float(om.get("peak_local_vram_mb", 0.0))
    safe_cap = vram_budget * 0.85
    vram_pct = min(100.0, (vram_peak / max(1.0, vram_budget)) * 100.0)
    safe_pct = min(100.0, (safe_cap / max(1.0, vram_budget)) * 100.0)
    now_str = datetime.now(timezone.utc).strftime("%Y-%m-%d %H:%M UTC")

    ow_fps = float(om.get("avg_rendered_fps", 0))
    ow_low = float(om.get("one_percent_low_fps", 0))
    ow_p99 = float(om.get("p99_frame_ms", 0))
    bs_fps = float(bm.get("avg_rendered_fps", 0))
    bs_low = float(bm.get("one_percent_low_fps", 0))
    bs_ms = float(bm.get("avg_frame_ms", 0))
    saved_mb = float(om.get("transient_vram_saved_mb", 0))
    spill_mb = float(om.get("peak_non_local_vram_mb", 0))
    edge_c = float(om.get("avg_gpu_edge_temp_c", 0))
    hot_c = float(om.get("peak_gpu_hotspot_temp_c", 0))
    clk_mhz = float(om.get("avg_gpu_clock_mhz", 0))
    pwr_w = float(om.get("avg_gpu_power_w", 0))
    active_draws = int(om.get("active_draws_avg", 0))
    total_inst = int(wl.get("openworld_instances", 0))
    dedup_psos = int(om.get("deduplicated_psos", 0))
    ram_mb = float(om.get("peak_process_ram_mb", 0))
    fsr_ver = html.escape(str(om.get("upscaler_version", "3.1.6")))
    sm_ver = html.escape(str(ft.get("max_shader_model", "?")))

    css = """
  :root {
    --bg:#0b0f17; --card:#131a27; --border:#233046; --text:#e6edf7;
    --muted:#8fa3bf; --accent:#22d3ee; --green:#34d399; --amber:#fbbf24;
  }
  * { box-sizing:border-box; margin:0; padding:0; }
  body {
    font-family:'Segoe UI',system-ui,sans-serif; color:var(--text);
    background:radial-gradient(circle at top,#141d2e,var(--bg));
    padding:28px; line-height:1.5;
  }
  .wrap { max-width:1120px; margin:0 auto; }
  header {
    display:flex; justify-content:space-between; align-items:flex-end;
    flex-wrap:wrap; gap:16px; margin-bottom:24px;
    border-bottom:1px solid var(--border); padding-bottom:16px;
  }
  h1 { font-size:28px; letter-spacing:-0.02em; }
  h1 span { color:var(--accent); }
  .sub { color:var(--muted); font-size:14px; }
  .badges { display:flex; gap:8px; flex-wrap:wrap; }
  .badge {
    background:#1b2538; border:1px solid var(--border); padding:4px 10px;
    border-radius:999px; font-size:12px; color:var(--accent); font-weight:600;
  }
  .grid {
    display:grid; grid-template-columns:repeat(auto-fit,minmax(230px,1fr));
    gap:16px; margin-bottom:20px;
  }
  .card {
    background:var(--card); border:1px solid var(--border);
    border-radius:14px; padding:18px;
  }
  .kpi-label {
    color:var(--muted); font-size:12px; text-transform:uppercase;
    letter-spacing:0.06em;
  }
  .kpi-val { font-size:30px; font-weight:700; margin:6px 0 2px; color:var(--green); }
  .kpi-sub { font-size:13px; color:var(--muted); }
  .bar-wrap {
    background:#0d131f; border:1px solid var(--border); border-radius:10px;
    height:22px; position:relative; overflow:hidden; margin:12px 0 8px;
  }
  .bar-fill {
    height:100%; background:linear-gradient(90deg,var(--green),var(--accent));
    border-radius:8px;
  }
  .bar-safe { position:absolute; top:0; bottom:0; width:2px; background:var(--amber); }
  pre {
    background:#090d14; border:1px solid var(--border); border-radius:10px;
    padding:14px; font-size:12px; overflow-x:auto; color:#b8c7dc; max-height:220px;
  }
  .two { display:grid; grid-template-columns:1fr 1fr; gap:16px; }
  @media (max-width:800px) { .two { grid-template-columns:1fr; } }
"""

    return f"""<!DOCTYPE html>
<html lang="en">
<head>
<meta charset="utf-8" />
<meta name="viewport" content="width=device-width,initial-scale=1" />
<title>M4ST-XBridge — 4 GB RDNA2 Dashboard</title>
<style>{css}</style>
</head>
<body>
<div class="wrap">
  <header>
    <div>
      <h1><span>M4ST-XBridge</span> · Low-VRAM Control Dashboard</h1>
      <div class="sub">{gpu_name} · {vram_total:.0f} MB VRAM · {now_str}</div>
    </div>
    <div class="badges">
      <span class="badge">SM {sm_ver}</span>
      <span class="badge">RT Tier {ft.get("raytracing_tier", "?")}</span>
      <span class="badge">Mesh Tier {ft.get("mesh_shader_tier", "?")}</span>
      <span class="badge">FSR {fsr_ver}</span>
      <span class="badge">MIT Clean-Room</span>
    </div>
  </header>

  <div class="grid">
    <div class="card">
      <div class="kpi-label">OpenWorld 3.6 GB Avg FPS</div>
      <div class="kpi-val">{ow_fps:.2f} FPS</div>
      <div class="kpi-sub">1% Low: {ow_low:.2f} FPS · p99: {ow_p99:.2f} ms</div>
    </div>
    <div class="card">
      <div class="kpi-label">Synthetic 1080p Baseline</div>
      <div class="kpi-val" style="color:var(--accent)">{bs_fps:.2f} FPS</div>
      <div class="kpi-sub">1% Low: {bs_low:.2f} FPS · Frame {bs_ms:.2f} ms</div>
    </div>
    <div class="card">
      <div class="kpi-label">Peak VRAM / Safe Budget</div>
      <div class="kpi-val">{vram_peak:.0f}
        <span style="font-size:16px;color:var(--muted)">/ {vram_budget:.0f} MB</span>
      </div>
      <div class="kpi-sub">Alias Saved: {saved_mb:.1f} MB · Spillover: {spill_mb:.1f} MB</div>
    </div>
    <div class="card">
      <div class="kpi-label">AMD ADL GPU Telemetry</div>
      <div class="kpi-val" style="color:var(--amber)">{edge_c:.1f}°C</div>
      <div class="kpi-sub">Hotspot {hot_c:.0f}°C · {clk_mhz:.0f} MHz · {pwr_w:.1f} W</div>
    </div>
  </div>

  <div class="card" style="margin-bottom:20px;">
    <div class="kpi-label">4 GB VRAM Budget Gauge (Amber = 85% Safe Ceiling @ {safe_cap:.0f} MB)</div>
    <div class="bar-wrap">
      <div class="bar-fill" style="width:{vram_pct:.1f}%"></div>
      <div class="bar-safe" style="left:{safe_pct:.1f}%"></div>
    </div>
    <div class="kpi-sub">Active Draws (GPU Culled): {active_draws} / {total_inst}
      · Dedup PSOs: {dedup_psos} · RAM: {ram_mb:.1f} MB</div>
  </div>

  <div class="two">
    <div class="card">
      <div class="kpi-label" style="margin-bottom:8px;">Hardware & Feature Probe (--probe)</div>
      <pre>{html.escape(probe_text.strip())}</pre>
    </div>
    <div class="card">
      <div class="kpi-label" style="margin-bottom:8px;">Xbox PSO Hardware Compile (--verify-xbox-pso)</div>
      <pre>{html.escape(pso_text.strip())}</pre>
    </div>
  </div>
</div>
</body>
</html>
"""


def main() -> int:
    parser = argparse.ArgumentParser(description="Generate M4ST-XBridge live HTML dashboard.")
    parser.add_argument("--from-json-dir", type=Path, default=None, help="Existing JSON directory")
    parser.add_argument("--open", action="store_true", help="Open HTML dashboard in browser")
    args = parser.parse_args()

    out_dir = ROOT / "benchmarks" / "results"
    out_dir.mkdir(parents=True, exist_ok=True)
    exe = ROOT / "build" / "release" / "xbridge_bench.exe"

    probe_text = "xbridge_bench.exe not found"
    pso_text = "xbridge_bench.exe not found"
    if exe.exists():
        probe_text = _run_bench(exe, ["--probe"]).stdout
        pso_text = _run_bench(exe, ["--verify-xbox-pso"]).stdout

    base_json = (args.from_json_dir or out_dir) / "xb_baseline_live.json"
    ow_json = (args.from_json_dir or out_dir) / "xb_openworld_opt_live.json"

    if exe.exists() and args.from_json_dir is None:
        _run_bench(exe, ["--frames", "180", "--warmup", "20", "--output-json", str(base_json)])
        _run_bench(
            exe,
            [
                "--scene", "openworld", "--instances", "8192", "--working-set-mb", "3600",
                "--predictive-ctrl", "--gpu-cull", "--transient-alias", "--upscaler", "fsr3",
                "--frames", "180", "--warmup", "20", "--output-json", str(ow_json),
            ],
        )

    base_data = json.loads(base_json.read_text(encoding="utf-8")) if base_json.exists() else {}
    ow_data = json.loads(ow_json.read_text(encoding="utf-8")) if ow_json.exists() else {}
    html_out = out_dir / "xbridge_dashboard.html"
    html_out.write_text(render_html(probe_text, pso_text, base_data, ow_data), encoding="utf-8")
    print(f"DASHBOARD_WRITTEN: {html_out}")
    if args.open:
        webbrowser.open(html_out.as_uri())
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
