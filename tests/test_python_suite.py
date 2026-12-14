"""Automated Python QA tests for M4ST-XBridge security, profile config, and benchmark comparator."""

import json
import tempfile
import unittest
from pathlib import Path

from agents.benchmark_runner import compare_against_baseline
from agents.presentmon_capture import parse_presentmon_csv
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


if __name__ == "__main__":
    unittest.main()
