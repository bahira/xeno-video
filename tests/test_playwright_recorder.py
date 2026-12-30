#!/usr/bin/env python3
"""Unit tests for Playwright recorder/diff and terminal-to-XV2 renderer."""
from __future__ import annotations

import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

from PIL import Image, ImageDraw

REPO_ROOT = Path(__file__).resolve().parent.parent
VIDEO_DIR = REPO_ROOT / "video"
if str(VIDEO_DIR) not in sys.path:
    sys.path.insert(0, str(VIDEO_DIR))

from term_to_xv2 import render_log_frames  # noqa: E402
from xeno_playwright_recorder import (  # noqa: E402
    _inspect_xsv1,
    compare_xsv1_files,
    diff_frames_exact,
)
from xeno_swarm_visual import XenoVideoNative, pack_xsv1  # noqa: E402


def _ui_frame(w: int, h: int, delta_box: bool = False) -> bytes:
    im = Image.new("RGB", (w, h), (15, 23, 42))
    dr = ImageDraw.Draw(im)
    dr.rectangle([8, 8, w - 9, 28], fill=(30, 41, 59), outline=(56, 189, 248))
    if delta_box:
        dr.rectangle([20, 40, 40, 60], fill=(244, 63, 94))
    else:
        dr.rectangle([20, 40, 40, 60], fill=(52, 211, 153))
    return im.tobytes()


class TestPlaywrightRecorderAndTerm(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.native = XenoVideoNative()

    def test_compare_xsv1_exact_and_diff_heatmap(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            p = Path(td)
            w, h = 128, 96
            g_frames = [_ui_frame(w, h, False), _ui_frame(w, h, False)]
            a_frames = [_ui_frame(w, h, False), _ui_frame(w, h, True)]
            g_path = p / "golden.xsv1"
            a_path = p / "actual.xsv1"
            d_png = p / "diff.png"
            g_blob, _ = pack_xsv1(g_frames, w, h, codec_mode="v2", native=self.native)
            a_blob, _ = pack_xsv1(a_frames, w, h, codec_mode="v2", native=self.native)
            g_path.write_bytes(g_blob)
            a_path.write_bytes(a_blob)

            info = _inspect_xsv1(g_path, native=self.native)
            self.assertTrue(info["bit_exact"])
            self.assertEqual(info["frames"], 2)

            same = compare_xsv1_files(g_path, g_path, native=self.native)
            self.assertTrue(same["bit_exact"])
            self.assertEqual(same["changed_pixels"], 0)

            diff = compare_xsv1_files(g_path, a_path, diff_png=d_png, native=self.native)
            self.assertFalse(diff["bit_exact"])
            self.assertEqual(diff["first_mismatch_frame"], 1)
            self.assertEqual(diff["bbox"], [20, 40, 40, 60])
            self.assertEqual(diff["changed_pixels"], 21 * 21)
            self.assertTrue(d_png.is_file())
            with Image.open(d_png) as im:
                self.assertEqual(im.size, (w, h))

    def test_diff_frame_count_mismatch(self) -> None:
        f = _ui_frame(64, 48, False)
        rep = diff_frames_exact([f], [f, f], 64, 48)
        self.assertFalse(rep["bit_exact"])
        self.assertIn("frame_count_mismatch", rep["reason"])

    def test_render_log_frames_scroll_xsv1_v2(self) -> None:
        lines = [f"PASS step={i:03d} check=crc32c bytes={i * 128} status=OK" for i in range(60)]
        frames = render_log_frames(lines, width=320, height=180, font_size=12, lines_per_frame=2, max_frames=8)
        self.assertEqual(len(frames), 8)
        blob, meta = pack_xsv1(frames, 320, 180, keyint=30, codec_mode="v2", native=self.native)
        self.assertLess(len(blob), meta["raw_bytes"] * 0.15)
        self.assertGreaterEqual(meta["type_counts"].get("P-SCRL", 0), 1)

    def test_cli_record_local_html_if_playwright_available(self) -> None:
        try:
            import playwright  # noqa: F401
        except ImportError:
            self.skipTest("playwright not installed")
        if not Path("/usr/bin/google-chrome").is_file():
            self.skipTest("/usr/bin/google-chrome absent")
        with tempfile.TemporaryDirectory() as td:
            p = Path(td)
            html = p / "page.html"
            rows = "".join(f"<div style='padding:14px;border-bottom:1px solid #334'>Log row {i} status=OK</div>" for i in range(40))
            html.write_text(f"<!doctype html><body style='margin:0;background:#0f172a;color:#e2e8f0;font-family:monospace'>{rows}</body>", encoding="utf-8")
            out = p / "rec.xsv1"
            proc = subprocess.run(
                [sys.executable, str(VIDEO_DIR / "xeno_playwright_recorder.py"), "record", str(html), str(out), "--viewport", "640x360", "--scrolls", "3", "--step-px", "120", "--arena-mib", "1"],
                capture_output=True, text=True, check=True,
            )
            data = json.loads(proc.stdout)
            self.assertEqual(data["frames"], 4)
            self.assertEqual(data["page_errors"], [])
            self.assertEqual(data["arena"]["sha256_ok"], "4/4")
            self.assertTrue(out.is_file())


if __name__ == "__main__":
    unittest.main(verbosity=2)
