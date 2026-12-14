"""Automated Python QA tests for M4ST-XBridge security, profile config, and benchmark comparator."""

import json
import tempfile
import unittest
from pathlib import Path

from agents.autotuner import score_candidate
from agents.benchmark_runner import compare_against_baseline
from agents.presentmon_capture import parse_presentmon_csv
from agents.soak_test import analyze_soak
from security.audit_deps import audit_manifest


ROOT = Path(__file__).resolve().parent.parent


class XBridgePythonTests(unittest.TestCase):
    def test_supply_chain_manifest_compliant(self) -> None:
        violations = audit_manifest(ROOT / "third_party" / "MANIFEST.json")
        self.assertEqual(violations, [])

    def test_rx6500m_profile_valid(self) -> None:
        prof = json.loads((ROOT / "profiles" / "rx6500m.json").read_text(encoding="utf-8"))
        self.assertEqual(prof["gpu"], "AMD Radeon RX 6500M")
        self.assertEqual(prof["vram_mb"], 4096)
        self.assertEqual(prof["backend"], "D3D12")
        self.assertEqual(prof["rendering"]["target_rendered_fps"], 30)
        self.assertEqual(prof["rendering"]["target_displayed_fps"], 60)

    def test_benchmark_comparator(self) -> None:
        base = {
            "workload": {"final_render_scale": 1.0},
            "metrics": {
                "avg_rendered_fps": 20.0,
                "one_percent_low_fps": 18.0,
                "avg_frame_ms": 50.0,
                "peak_local_vram_mb": 100.0,
                "frame_generation_active": False,
                "avg_displayed_fps": 20.0,
            },
        }
        cand = {
            "workload": {"final_render_scale": 0.85},
            "metrics": {
                "avg_rendered_fps": 30.0,
                "one_percent_low_fps": 27.0,
                "avg_frame_ms": 33.333,
                "peak_local_vram_mb": 95.0,
                "frame_generation_active": False,
                "avg_displayed_fps": 30.0,
            },
        }
        delta = compare_against_baseline(base, cand)
        self.assertEqual(delta["fps_delta_pct"], 50.0)
        self.assertEqual(delta["one_pct_low_delta_pct"], 50.0)
        self.assertEqual(delta["vram_delta_mb"], -5.0)
        self.assertFalse(delta["frame_gen_active"])

    def test_presentmon_v2_csv_parser(self) -> None:
        csv_text = (
            "Application,FrameType,FrameTime,GPUBusy,DisplayLatency,DisplayedTime\n"
            "xbridge_bench.exe,Application,12.0,10.0,16.0,8.0\n"
            "xbridge_bench.exe,Application,12.5,2.0,16.5,8.0\n"
            "xbridge_bench.exe,Application,12.5,10.0,16.0,8.0\n"
            "xbridge_bench.exe,Application,12.5,2.0,16.5,8.0\n"
            "xbridge_bench.exe,Application,12.5,10.0,16.0,NA\n"
        )
        with tempfile.TemporaryDirectory() as tmp:
            p = Path(tmp) / "pm.csv"
            p.write_text(csv_text, encoding="utf-8")
            res = parse_presentmon_csv(p)
        self.assertEqual(res["rows"], 5)
        self.assertEqual(res["displayed_frames"], 4)
        self.assertEqual(res["dropped_or_non_displayed"], 1)
        self.assertEqual(res["etw_presented_fps"], 80.0)
        self.assertEqual(res["etw_displayed_fps"], 64.0)

    def test_autotuner_scoring_and_vram_guard(self) -> None:
        ok, score_ok, _ = score_candidate(
            {"peak_local_vram_mb": 450.0, "avg_rendered_fps": 36.0, "one_percent_low_fps": 34.0},
            scale=0.67, vram_budget_mb=3444.0, displayed_fps=71.6,
        )
        self.assertTrue(ok)
        self.assertGreater(score_ok, 1000.0)

        bad_vram, score_bad, reason = score_candidate(
            {"peak_local_vram_mb": 3100.0, "avg_rendered_fps": 60.0, "one_percent_low_fps": 55.0},
            scale=0.67, vram_budget_mb=3444.0, displayed_fps=60.0,
        )
        self.assertFalse(bad_vram)
        self.assertLess(score_bad, 0.0)
        self.assertIn("VRAM", reason)

    def test_soak_leak_detector(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            p_csv = Path(tmp) / "soak.csv"
            p_json = Path(tmp) / "soak.json"
            p_csv.write_text(
                "frame_index,frame_ms,cpu_record_ms,gpu_wait_ms,render_scale,draw_calls,local_vram_mb\n"
                "0,20.0,1.0,0.5,0.67,800,200.0\n"
                "1,20.1,1.0,0.5,0.67,800,200.0\n"
                "2,20.2,1.0,0.5,0.67,800,200.0\n"
                "3,20.1,1.0,0.5,0.67,800,200.0\n",
                encoding="utf-8",
            )
            p_json.write_text(
                json.dumps({
                    "metrics": {
                        "avg_rendered_fps": 49.75,
                        "one_percent_low_fps": 49.5,
                        "p99_frame_ms": 20.2,
                        "max_frame_ms": 20.2,
                        "peak_local_vram_mb": 200.0,
                    }
                }),
                encoding="utf-8",
            )
            rep = analyze_soak(p_csv, p_json)
        self.assertFalse(rep["vram_leak_detected"])
        self.assertEqual(rep["vram_drift_mb"], 0.0)


if __name__ == "__main__":
    unittest.main()
