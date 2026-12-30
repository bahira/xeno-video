#!/usr/bin/env python3
"""Unit tests for XENO Visual Swarm Context Protocol (`xeno_swarm_visual.py`).

Uses stdlib `unittest` so it executes cleanly under both `python3` and `pytest`.
"""
from __future__ import annotations

import math
from pathlib import Path
import sys
import tempfile
import unittest

from PIL import Image, ImageDraw

REPO_ROOT = Path(__file__).resolve().parent.parent
VIDEO_DIR = REPO_ROOT / "video"
if str(VIDEO_DIR) not in sys.path:
    sys.path.insert(0, str(VIDEO_DIR))

from xeno_swarm_visual import (  # noqa: E402
    XSV1_HDR,
    XVL_HDR,
    XenoVideoNative,
    XVMSwarmVisualArena,
    format_board_summary,
    materialize_preview,
    pack_xsv1,
    unpack_xsv1,
)


def _make_synthetic_ui_frames(w: int = 128, h: int = 96, n: int = 6) -> list[bytes]:
    frames: list[bytes] = []
    for i in range(n):
        im = Image.new("RGB", (w, h), (11, 15, 25))
        dr = ImageDraw.Draw(im)
        dr.rectangle([4, 4, w - 5, 20], fill=(22, 33, 62), outline=(56, 189, 248))
        dr.text((10, 7), f"XENO frame {i}", fill=(241, 245, 249))
        bx = 8 + (i % 4) * 26
        dr.rectangle([bx, 28, bx + 22, 42], fill=(52, 211, 153))
        if i == n - 1:
            frames.append(frames[-1])
        else:
            dr.rectangle([10, 52, 10 + (i + 1) * 18, 64], fill=(168, 85, 247))
            frames.append(im.tobytes())
    return frames


class TestSwarmVisual(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls.native = XenoVideoNative()
        repo_res = REPO_ROOT.resolve()
        assert repo_res not in cls.native.xv_so.resolve().parents
        assert repo_res not in cls.native.helper_so.resolve().parents

    def test_xsv1_roundtrip_bit_exact_std_and_adaptive(self) -> None:
        w, h = 128, 96
        frames = _make_synthetic_ui_frames(w, h, 6)
        for adaptive in (False, True):
            blob, enc_meta = pack_xsv1(
                frames, w, h, keyint=30, adaptive_plane=adaptive, native=self.native
            )
            self.assertEqual(enc_meta["xsv1_bytes"], len(blob))
            self.assertGreaterEqual(enc_meta["type_counts"].get("skip", 0), 1)
            dec_frames, dec_meta = unpack_xsv1(blob, native=self.native)
            self.assertTrue(dec_meta["bit_exact"])
            self.assertEqual(dec_meta["healed_frames"], 0)
            self.assertEqual(dec_meta["raw_sha256"], enc_meta["raw_sha256"])
            self.assertEqual(len(dec_frames), len(frames))
            for src, dst in zip(frames, dec_frames):
                stats = self.native.rgb_diff_stats(src, dst, w, h)
                self.assertTrue(stats["bit_exact"])
                self.assertEqual(stats["sse"], 0)
                self.assertTrue(math.isinf(stats["psnr_db"]))

    def test_xsv1_v2_scroll_and_lzt_roundtrip(self) -> None:
        w, h = 128, 96
        base = bytearray(w * h * 3)
        for y in range(h):
            row_col = (y * 37) & 0xFF
            for x in range(w):
                idx = (y * w + x) * 3
                base[idx] = (row_col ^ ((x * 13) & 0xFF)) & 0xFF
                base[idx + 1] = ((row_col + x * 5) ^ ((y // 4) * 29)) & 0xFF
                base[idx + 2] = ((row_col * 3 + x) & 0xFF)
        dy = 12
        scrolled = bytearray(w * h * 3)
        stride = w * 3
        scrolled[: (h - dy) * stride] = base[dy * stride :]
        scrolled[(h - dy) * stride :] = b"\x11\x22\x33" * (dy * w)
        frames = [bytes(base), bytes(scrolled)]
        blob, enc_meta = pack_xsv1(frames, w, h, keyint=30, codec_mode="v2", native=self.native)
        self.assertGreaterEqual(enc_meta["type_counts"].get("P-SCRL", 0), 1)
        dec_frames, dec_meta = unpack_xsv1(blob, native=self.native)
        self.assertTrue(dec_meta["bit_exact"])
        self.assertEqual(dec_frames, frames)
        ui_frames = _make_synthetic_ui_frames(w, h, 4)
        ui_blob, _ = pack_xsv1(ui_frames, w, h, keyint=30, codec_mode="v2", native=self.native)
        ui_dec, ui_dec_meta = unpack_xsv1(ui_blob, native=self.native)
        self.assertTrue(ui_dec_meta["bit_exact"])
        self.assertEqual(ui_dec, ui_frames)

    def test_xsv1_lazarus_heals_4_scattered_bytes_and_rejects_5(self) -> None:
        w, h = 128, 96
        frames = _make_synthetic_ui_frames(w, h, 3)
        blob, enc_meta = pack_xsv1(frames, w, h, adaptive_plane=True, native=self.native)
        buf = bytearray(blob)
        f0_start = XSV1_HDR.size + XVL_HDR.size
        _, f0_len, _ = XVL_HDR.unpack_from(blob, XSV1_HDR.size)
        self.assertGreaterEqual(f0_len, 40)
        fault_offsets = [3, 11, 19, min(f0_len - 2, 31)]
        for off in fault_offsets:
            buf[f0_start + off] ^= 0x5A

        with self.assertRaisesRegex(ValueError, "CRC32C mismatch"):
            unpack_xsv1(bytes(buf), native=self.native, allow_lazarus_heal=False)

        dec_frames, dec_meta = unpack_xsv1(
            bytes(buf),
            native=self.native,
            allow_lazarus_heal=True,
            known_fault_offsets={0: fault_offsets},
        )
        self.assertEqual(dec_meta["healed_frames"], 1)
        self.assertEqual(dec_meta["raw_sha256"], enc_meta["raw_sha256"])
        self.assertEqual(dec_frames[0], frames[0])

        buf1 = bytearray(blob)
        buf1[f0_start + 7] ^= 0x3C
        dec1, meta1 = unpack_xsv1(bytes(buf1), native=self.native, allow_lazarus_heal=True)
        self.assertEqual(meta1["healed_frames"], 1)
        self.assertEqual(dec1[0], frames[0])

        buf5 = bytearray(blob)
        bad5 = [2, 9, 17, 23, min(f0_len - 1, 35)]
        for off in bad5:
            buf5[f0_start + off] ^= 0xA5
        with self.assertRaises(ValueError):
            unpack_xsv1(
                bytes(buf5),
                native=self.native,
                allow_lazarus_heal=True,
                known_fault_offsets={0: bad5},
            )

    def test_xvm_swarm_visual_arena_bounds_pinning_and_tamper(self) -> None:
        w, h = 128, 96
        raw_one = w * h * 3
        frames = _make_synthetic_ui_frames(w, h, 8)
        arena = XVMSwarmVisualArena(max_hot_bytes=int(raw_one * 2.5), native=self.native)
        sids = []
        for i, rgb in enumerate(frames):
            sid = arena.put_frame(
                f"f{i}", rgb, w, h,
                utility=10.0 if i == 0 else 1.0,
                pinned=(i == 0),
            )
            sids.append(sid)

        st = arena.stats()
        if (REPO_ROOT.parent / "xeno-lang" / "tools" / "persistent_runner.py").is_file():
            self.assertEqual(st["evict_backend"], "xl-c99")
        self.assertEqual(st["pinned_evictions"], 0)
        self.assertGreaterEqual(st["evictions"], 4)
        self.assertLessEqual(st["peak_hot_bytes"], arena.max_hot_bytes)
        self.assertLessEqual(st["hot_bytes"], arena.max_hot_bytes)
        self.assertTrue(any(s.slot_id == sids[0] and s.pinned for s in arena.hot))

        for sid, expected in zip(sids, frames):
            self.assertEqual(arena.restore_frame(sid), expected)

        cold_sid = next(sid for sid in sids if all(s.slot_id != sid for s in arena.hot))
        arena.tamper_cold_slab_for_test(cold_sid, offset=3)
        with self.assertRaises(ValueError):
            arena.restore_frame(cold_sid)

    def test_materialize_preview_and_board_summary(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            tmp_path = Path(td)
            w, h = 128, 96
            frames = _make_synthetic_ui_frames(w, h, 4)
            blob, enc_meta = pack_xsv1(frames, w, h, native=self.native)
            xsv1_path = tmp_path / "demo.xsv1"
            xsv1_path.write_bytes(blob)

            prev = materialize_preview(
                frames, w, h, tmp_path, "demo", labels=["a", "b", "c", "d"], gif_width=96
            )
            with Image.open(prev["keyframe_png"]) as im:
                self.assertEqual(im.size, (w, h))
            with Image.open(prev["sheet_png"]) as im:
                self.assertGreater(im.width, 0)
                self.assertGreater(im.height, 0)
            with Image.open(prev["gif"]) as im:
                self.assertEqual(im.format, "GIF")
                self.assertGreaterEqual(getattr(im, "n_frames", 1), 2)

            summary = format_board_summary("demo", enc_meta, prev, xsv1_path)
            self.assertEqual(summary["tag"], "[visual]")
            self.assertEqual(summary["psnr"], "inf")
            self.assertEqual(summary["xsv1_bytes"], len(blob))


if __name__ == "__main__":
    unittest.main(verbosity=2)
