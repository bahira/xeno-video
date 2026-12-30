#!/usr/bin/env python3
"""term_to_xv2.py — Render scrolling terminal/CI logs directly to .xv2 (via CLI stdin) or XSV1 v2.

Demonstrates `P-SCRL` (type 9) 1D vertical scroll prediction on real text logs.
"""
from __future__ import annotations

import argparse
import io
import json
from pathlib import Path
import re
import subprocess
import sys
import time
from typing import List, Optional, Sequence

from PIL import Image, ImageDraw, ImageFont

VIDEO_DIR = Path(__file__).resolve().parent
if str(VIDEO_DIR) not in sys.path:
    sys.path.insert(0, str(VIDEO_DIR))

ANSI_RE = re.compile(r"\x1b\[[0-9;]*[A-Za-z]")


def _load_mono_font(size: int) -> ImageFont.ImageFont:
    for cand in (
        "/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf",
        "/usr/share/fonts/truetype/liberation/LiberationMono-Regular.ttf",
    ):
        if Path(cand).is_file():
            return ImageFont.truetype(cand, size=size)
    return ImageFont.load_default()


def render_log_frames(
    lines: Sequence[str],
    *,
    width: int = 960,
    height: int = 540,
    font_size: int = 14,
    lines_per_frame: int = 2,
    max_frames: int = 30,
) -> List[bytes]:
    font = _load_mono_font(font_size)
    line_h = font_size + 4
    pad_x, pad_y = 12, 10
    rows = max(1, (height - 2 * pad_y) // line_h)
    clean = [ANSI_RE.sub("", ln.rstrip("\r\n"))[:140] for ln in lines]
    if not clean:
        clean = ["(empty log)"]

    frames: List[bytes] = []
    # Seed initial full screen and scroll cleanly by lines_per_frame rows.
    bg = (11, 16, 26)
    fg = (226, 232, 240)
    hdr_bg = (22, 33, 52)
    hdr_fg = (56, 189, 248)

    cursor = min(len(clean), rows)
    for _ in range(max_frames):
        im = Image.new("RGB", (width, height), bg)
        dr = ImageDraw.Draw(im)
        window = clean[max(0, cursor - rows) : cursor]
        for r, text in enumerate(window):
            y = pad_y + r * line_h
            color = hdr_fg if (text.startswith(("PASS", "OK", "[PASS]", "commit ")) or r == 0 and cursor == min(len(clean), rows)) else fg
            if r == 0 and text.startswith("===") :
                dr.rectangle([0, y - 2, width, y + line_h - 2], fill=hdr_bg)
            dr.text((pad_x, y), text, fill=color, font=font)
        frames.append(im.tobytes())
        if cursor >= len(clean):
            break
        cursor = min(len(clean), cursor + max(1, lines_per_frame))
    return frames


def main(argv: Optional[Sequence[str]] = None) -> int:
    ap = argparse.ArgumentParser(description="Stream scrolling text/CI logs into .xv2 or .xsv1")
    ap.add_argument("out", type=Path, help="Output .xv2 or .xsv1 path")
    ap.add_argument("--input", type=Path, help="Log file path (default: stdin)")
    ap.add_argument("--width", type=int, default=960)
    ap.add_argument("--height", type=int, default=540)
    ap.add_argument("--font-size", type=int, default=14)
    ap.add_argument("--lines-per-frame", type=int, default=2)
    ap.add_argument("--max-frames", type=int, default=30)
    ap.add_argument("--fps", type=int, default=15)
    ap.add_argument("--keyint", type=int, default=30)
    ap.add_argument("--cli", type=Path, default=Path("/tmp/xeno-video-build/xeno_video_cli"))
    ap.add_argument("--compare-png", action="store_true", help="Measure intra PNG lvl=6 baseline too")
    args = ap.parse_args(argv)

    text = args.input.read_text(encoding="utf-8", errors="replace") if args.input else sys.stdin.read()
    lines = text.splitlines()
    frames = render_log_frames(
        lines,
        width=args.width,
        height=args.height,
        font_size=args.font_size,
        lines_per_frame=args.lines_per_frame,
        max_frames=args.max_frames,
    )
    raw_bytes = len(frames) * args.width * args.height * 3
    args.out.parent.mkdir(parents=True, exist_ok=True)
    t0 = time.perf_counter()

    if args.out.suffix.lower() == ".xsv1":
        from xeno_swarm_visual import XenoVideoNative, pack_xsv1

        blob, meta = pack_xsv1(frames, args.width, args.height, keyint=args.keyint, codec_mode="v2", native=XenoVideoNative())
        args.out.write_bytes(blob)
        cli_line = None
        types = meta["type_counts"]
    else:
        if not args.cli.is_file():
            print(f"ERROR: CLI not found at {args.cli} (run `make cli`)", file=sys.stderr)
            return 2
        proc = subprocess.run(
            [str(args.cli), "encode", str(args.out), str(args.width), str(args.height), str(args.fps), str(args.keyint), "-"],
            input=b"".join(frames),
            capture_output=True,
            check=True,
        )
        cli_line = proc.stdout.decode("utf-8", errors="replace").strip()
        types = None

    enc_ms = (time.perf_counter() - t0) * 1000.0
    out_bytes = args.out.stat().st_size
    report = {
        "out": str(args.out),
        "frames": len(frames),
        "viewport": [args.width, args.height],
        "raw_bytes": raw_bytes,
        "out_bytes": out_bytes,
        "pct_raw": round(100.0 * out_bytes / raw_bytes, 3),
        "encode_ms": round(enc_ms, 2),
    }
    if cli_line:
        report["cli"] = cli_line
    if types is not None:
        report["types"] = types
    if args.compare_png:
        tp0 = time.perf_counter()
        png_bytes = 0
        for raw in frames:
            buf = io.BytesIO()
            Image.frombytes("RGB", (args.width, args.height), raw).save(buf, format="PNG", compress_level=6)
            png_bytes += buf.tell()
        report["png_lvl6_bytes"] = png_bytes
        report["png_lvl6_pct"] = round(100.0 * png_bytes / raw_bytes, 3)
        report["png_lvl6_ms"] = round((time.perf_counter() - tp0) * 1000.0, 2)
        report["vs_png_x"] = round(png_bytes / out_bytes, 2) if out_bytes else None

    print(json.dumps(report, indent=2))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
