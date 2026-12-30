#!/usr/bin/env python3
"""Unit and integration tests for `video/xeno_dataset.py` (stdlib + Pillow)."""
from __future__ import annotations

import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

REPO_ROOT = Path(__file__).resolve().parent.parent
VIDEO_DIR = REPO_ROOT / "video"
if str(VIDEO_DIR) not in sys.path:
    sys.path.insert(0, str(VIDEO_DIR))

from xeno_dataset import Xv2Dataset, changed_patch_mask  # noqa: E402
from xeno_swarm_visual import XVL_HDR, XenoVideoNative  # noqa: E402


def _build_test_frames(w: int = 128, h: int = 96) -> list[bytes]:
    raw = w * h * 3
    stride = w * 3
    f0 = bytearray(raw)
    for y in range(h):
        band = (y * 17) & 0xFF
        for x in range(w):
            o = y * stride + x * 3
            f0[o] = (band ^ (x * 7)) & 0xFF
            f0[o + 1] = ((band + x * 5) ^ ((y & 7) * 29)) & 0xFF
            f0[o + 2] = (band * 3 + x) & 0xFF
    # Frame 1: exact skip
    f1 = bytearray(f0)
    # Frame 2: small 12x12 edit strictly inside patch (1, 1) for patch_size=16
    f2 = bytearray(f0)
    for y in range(18, 30):
        for x in range(18, 30):
            o = y * stride + x * 3
            f2[o], f2[o + 1], f2[o + 2] = 250, 20, 40
    # Frame 3: new keyframe (keyint=3) vertical scroll up dy=+12
    dy = 12
    f3 = bytearray(raw)
    f3[: (h - dy) * stride] = f2[dy * stride :]
    f3[(h - dy) * stride :] = b"\x0c\x18\x30" * (dy * w)
    # Frame 4: vertical scroll up dy=+12 relative to f3 (triggers P-SCRL with dy=12!)
    f4 = bytearray(raw)
    f4[: (h - dy) * stride] = f3[dy * stride :]
    f4[(h - dy) * stride :] = b"\x14\x20\x38" * (dy * w)
    # Frame 5: vertical scroll down dy=-8 relative to f4 (triggers P-SCRL with dy=-8!)
    dn = 8
    f5 = bytearray(raw)
    f5[dn * stride :] = f4[: (h - dn) * stride]
    f5[: dn * stride] = b"\x20\x10\x40" * (dn * w)
    return [bytes(f) for f in (f0, f1, f2, f3, f4, f5)]


def _ensure_cli(build_dir: Path) -> Path:
    cli = build_dir / "xeno_video_cli"
    if cli.is_file():
        return cli
    subprocess.run(
        ["make", f"BUILD_DIR={build_dir}", "cli"],
        cwd=str(REPO_ROOT),
        check=True,
        capture_output=True,
    )
    return cli


class TestXv2Dataset(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.td = tempfile.TemporaryDirectory(prefix="xv2-ds-test-")
        cls.tmp = Path(cls.td.name)
        cls.w, cls.h = 128, 96
        cls.frames = _build_test_frames(cls.w, cls.h)
        cli = _ensure_cli(cls.tmp / "build")
        cls.shard = cls.tmp / "sample.xv2"
        subprocess.run(
            [str(cli), "encode", str(cls.shard), str(cls.w), str(cls.h), "15", "3", "-"],
            input=b"".join(cls.frames),
            check=True,
            capture_output=True,
        )
        cls.native = XenoVideoNative()

    @classmethod
    def tearDownClass(cls) -> None:
        cls.td.cleanup()

    def test_zero_decode_scan_and_random_access(self) -> None:
        with Xv2Dataset(self.shard, native=self.native) as ds:
            self.assertEqual(len(ds), len(self.frames))
            self.assertEqual(len(ds.keys), 2)
            metas = ds.scan_frames()
            self.assertTrue(metas[1].is_skip)
            self.assertEqual(ds.active_indices(), [0, 2, 3, 4, 5])
            scrolls = ds.scroll_events()
            self.assertTrue(any(fidx == 4 and dy == 12 for fidx, dy in scrolls), scrolls)
            # Out-of-order random-access IDX1 seek must remain bit-exact
            for idx in (5, 2, 0, 4, 1, 3, 3):
                self.assertEqual(ds.get_frame(idx), self.frames[idx], f"mismatch frame {idx}")

    def test_transition_clips_patch_mask_and_manifest(self) -> None:
        with Xv2Dataset(self.shard, native=self.native) as ds:
            p0, p1, meta = ds.get_transition(1, patch_size=16)
            self.assertEqual(p0, self.frames[1])
            self.assertEqual(p1, self.frames[2])
            self.assertEqual(meta["active_patches"], 1)
            self.assertEqual(meta["coords"], [(1, 1)])

            pm_same = changed_patch_mask(self.frames[0], self.frames[1], self.w, self.h, patch_size=16)
            self.assertEqual(pm_same["active_patches"], 0)
            self.assertEqual(pm_same["active_ratio"], 0.0)

            clips = list(ds.iter_clips(clip_len=3, stride=1, drop_skips=True))
            self.assertEqual(len(clips), 3)
            self.assertEqual([m.frame_idx for m in clips[0][1]], [0, 2, 3])
            self.assertEqual(clips[0][0][1], self.frames[2])

            manifest_path = self.tmp / "manifest.jsonl"
            summary = ds.export_manifest(manifest_path, compute_patches=True, patch_size=16)
            self.assertEqual(summary["frames"], 6)
            self.assertEqual(summary["active_frames"], 5)
            rows = [json.loads(line) for line in manifest_path.read_text(encoding="utf-8").splitlines()]
            self.assertEqual(len(rows), 6)
            self.assertEqual(rows[2]["active_patches"], 1)

    def test_crc_tamper_fails_closed(self) -> None:
        bad = self.tmp / "bad.xv2"
        buf = bytearray(self.shard.read_bytes())
        _, tlen, _ = XVL_HDR.unpack_from(buf, 28)
        self.assertGreater(tlen, 10)
        buf[28 + XVL_HDR.size + 4] ^= 0x55
        bad.write_bytes(buf)
        with Xv2Dataset(bad, native=self.native, verify_crc=True) as ds:
            with self.assertRaisesRegex(ValueError, "CRC32C mismatch"):
                ds.get_frame(0)


if __name__ == "__main__":
    unittest.main(verbosity=2)
