#!/usr/bin/env python3
"""Reproducible zero-Playwright UI/synthetic codec benchmark suite.

Compares XENO v1 (Mode 3 tANS-10), XENO v2 (LZ77 + tANS-11 types 7/8),
PNG (compress_level=6), and lossless WebP across 5 workloads (640x480 RGB24),
verifying exact bit-equality (SHA-256) and writing a JSON receipt.
"""
from __future__ import annotations

import argparse
from datetime import datetime, timezone
import hashlib
import io
import json
from pathlib import Path
import random
import sys
import time

from PIL import Image, ImageDraw

REPO_ROOT = Path(__file__).resolve().parent.parent
VIDEO_DIR = REPO_ROOT / "video"
if str(VIDEO_DIR) not in sys.path:
    sys.path.insert(0, str(VIDEO_DIR))

from xeno_swarm_visual import FRAME_TYPE_NAMES, XenoVideoNative  # noqa: E402


def _make_workloads(w: int = 640, h: int = 480) -> dict[str, list[bytes]]:
    rng = random.Random(20261230)

    # 1. Flat UI + moving cursor (10 frames)
    flat: list[bytes] = []
    for f in range(10):
        im = Image.new("RGB", (w, h), (248, 250, 252))
        dr = ImageDraw.Draw(im)
        dr.rectangle([0, 0, w - 1, 32], fill=(15, 23, 42))
        dr.rectangle([16, 48, w - 16, h - 16], outline=(203, 213, 225), width=2)
        dr.rectangle([40 + f * 24, 120, 88 + f * 24, 168], fill=(37, 99, 235))
        flat.append(im.tobytes())

    # 2. Text-dense dashboard (10 frames)
    dash: list[bytes] = []
    for f in range(10):
        im = Image.new("RGB", (w, h), (14, 18, 28))
        dr = ImageDraw.Draw(im)
        dr.rectangle([0, 0, w - 1, 36], fill=(24, 34, 56))
        for row in range(18):
            y = 50 + row * 22
            dr.rounded_rectangle([16, y, w - 16, y + 18], radius=3, fill=(22, 29, 44), outline=(45, 58, 84))
            dr.text((28, y + 3), f"XENO Row {row:02d} status=VERIFIED frame={f} memcmp=0 PSNR=inf", fill=(226, 232, 240))
        x0 = 40 + f * 30
        dr.rounded_rectangle([x0, 120, x0 + 116, 150], radius=6, fill=(16, 185, 129))
        dr.text((x0 + 12, 130), "ACTIVE JOB", fill=(10, 14, 22))
        dash.append(im.tobytes())

    # 3. Scrolling terminal log (10 frames)
    term: list[bytes] = []
    lines = [f"[{i:03d}] ok shard={i%8} crc32c=0x{(i*2654435761)&0xFFFFFFFF:08X} heal=0" for i in range(40)]
    for f in range(10):
        im = Image.new("RGB", (w, h), (9, 13, 22))
        dr = ImageDraw.Draw(im)
        for row in range(28):
            dr.text((12, 8 + row * 16), lines[row + f], fill=(134, 239, 172))
        term.append(im.tobytes())

    # 4. Smooth gradient (3 frames)
    grad_b = bytearray(w * h * 3)
    for y in range(h):
        for x in range(w):
            o = (y * w + x) * 3
            grad_b[o] = (x * 255) // w
            grad_b[o + 1] = (y * 255) // h
            grad_b[o + 2] = (x + y) & 0xFF
    grad = [bytes(grad_b)]

    # 5. Incompressible noise (1 frame)
    noise = [bytes(rng.getrandbits(8) for _ in range(w * h * 3))]

    return {
        "flat_ui_10f": flat,
        "dashboard_10f": dash,
        "dashboard_intra": [dash[0]],
        "terminal_10f": term,
        "gradient_1f": grad,
        "noise_1f": noise,
    }


def _pil_bytes(frames: list[bytes], w: int, h: int, fmt: str, **kwargs) -> tuple[int, float]:
    t0 = time.perf_counter()
    total = 0
    for rgb in frames:
        buf = io.BytesIO()
        Image.frombytes("RGB", (w, h), rgb).save(buf, format=fmt, **kwargs)
        total += buf.tell()
    return total, (time.perf_counter() - t0) * 1000.0


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", type=Path, default=None, help="Optional JSON receipt path")
    args = ap.parse_args()

    w, h = 640, 480
    eng = XenoVideoNative()
    workloads = _make_workloads(w, h)
    results = []

    for name, frames in workloads.items():
        raw = sum(len(f) for f in frames)
        raw_sha = hashlib.sha256(b"".join(frames)).hexdigest()

        # v1 Mode 3
        t0 = time.perf_counter()
        pkts_v1, prev = [], None
        for rgb in frames:
            p = eng.encode_frame(rgb, w, h, prev, adaptive_plane=False, v2=False)
            pkts_v1.append(p)
            prev = rgb
        enc_v1_ms = (time.perf_counter() - t0) * 1000.0
        sz_v1 = sum(len(p) for p in pkts_v1)

        # v2 (LZ77 + tANS-11)
        t0 = time.perf_counter()
        pkts_v2, prev = [], None
        tcounts: dict[str, int] = {}
        for rgb in frames:
            p = eng.encode_frame(rgb, w, h, prev, adaptive_plane=False, v2=True)
            pkts_v2.append(p)
            tn = FRAME_TYPE_NAMES.get(p[0], str(p[0]))
            tcounts[tn] = tcounts.get(tn, 0) + 1
            prev = rgb
        enc_v2_ms = (time.perf_counter() - t0) * 1000.0
        sz_v2 = sum(len(p) for p in pkts_v2)

        t0 = time.perf_counter()
        dec_hash = hashlib.sha256()
        prev = None
        for p in pkts_v2:
            d = eng.decode_frame(p, w, h, prev)
            dec_hash.update(d)
            prev = d
        dec_v2_ms = (time.perf_counter() - t0) * 1000.0
        exact = dec_hash.hexdigest() == raw_sha
        assert exact, f"roundtrip mismatch on {name}"

        sz_png, ms_png = _pil_bytes(frames, w, h, "PNG", compress_level=6)
        sz_webp, ms_webp = _pil_bytes(frames, w, h, "WEBP", lossless=True, method=4)

        row = {
            "workload": name,
            "frames": len(frames),
            "raw_bytes": raw,
            "v1_bytes": sz_v1,
            "v1_pct": round(100.0 * sz_v1 / raw, 2),
            "v1_enc_ms": round(enc_v1_ms, 2),
            "v2_bytes": sz_v2,
            "v2_pct": round(100.0 * sz_v2 / raw, 2),
            "v2_enc_ms": round(enc_v2_ms, 2),
            "v2_dec_ms": round(dec_v2_ms, 2),
            "v2_types": tcounts,
            "v2_vs_v1_x": round(sz_v1 / sz_v2, 2),
            "png_bytes": sz_png,
            "png_pct": round(100.0 * sz_png / raw, 2),
            "png_enc_ms": round(ms_png, 2),
            "webp_lossless_bytes": sz_webp,
            "webp_lossless_pct": round(100.0 * sz_webp / raw, 2),
            "webp_enc_ms": round(ms_webp, 2),
            "exact": exact,
            "raw_sha256": raw_sha,
        }
        results.append(row)
        print(
            f"{name:16s} | v1={row['v1_pct']:6.2f}% | v2={row['v2_pct']:6.2f}% ({row['v2_vs_v1_x']:.2f}x<v1) "
            f"| PNG={row['png_pct']:6.2f}% | WebP={row['webp_lossless_pct']:6.2f}% "
            f"| enc_v2={row['v2_enc_ms']:6.1f}ms dec_v2={row['v2_dec_ms']:5.1f}ms "
            f"| types={tcounts} exact={exact}"
        )

    payload = {
        "suite": "xeno-video-ui-bench",
        "timestamp_utc": datetime.now(timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ"),
        "resolution": f"{w}x{h}",
        "note": "PNG and WebP lossless are intra-only per-frame baselines; v1/v2 use inter-frame coding on *_10f workloads.",
        "results": results,
    }
    canon = json.dumps(payload, sort_keys=True, separators=(",", ":")).encode("utf-8")
    payload["payload_sha256"] = hashlib.sha256(canon).hexdigest()

    if args.out is not None:
        args.out.parent.mkdir(parents=True, exist_ok=True)
        args.out.write_text(json.dumps(payload, indent=2) + "\n", encoding="utf-8")
        print(f"Wrote receipt: {args.out}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
