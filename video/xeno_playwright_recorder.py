#!/usr/bin/env python3
"""xeno_playwright_recorder.py — Lossless E2E / Agent visual recorder & golden-master diff.

Uses `XSV1 v2` (`.xv v2`: I-LZT / P-LZT / P-SCRL + per-frame XVL1 CRC32C) and
optional bounded-RAM `XVMSwarmVisualArena` memory tracking.

Subcommands:
  record  <url_or_path> <out.xsv1> [--viewport 1280x720] [--scrolls 6]
          [--step-px 420] [--wait-ms 120] [--keyint 30] [--arena-mib 0]
          [--actions actions.json] [--preview-dir DIR]
  compare <golden.xsv1> <actual.xsv1> [--diff-png out.png] [--json-out report.json]
  info    <file.xsv1>
"""
from __future__ import annotations

import argparse
import hashlib
import io
import json
from pathlib import Path
import sys
import time
from typing import Any, Dict, List, Optional, Sequence, Tuple

from PIL import Image

VIDEO_DIR = Path(__file__).resolve().parent
if str(VIDEO_DIR) not in sys.path:
    sys.path.insert(0, str(VIDEO_DIR))

from xeno_swarm_visual import (  # noqa: E402
    XSV1_HDR,
    XVL_HDR,
    XenoVideoNative,
    XVMSwarmVisualArena,
    materialize_preview,
    pack_xsv1,
    unpack_xsv1,
)


def parse_viewport(spec: str) -> Tuple[int, int]:
    parts = spec.lower().split("x")
    if len(parts) != 2:
        raise argparse.ArgumentTypeError(f"Invalid viewport {spec!r} (expected WxH)")
    w, h = int(parts[0]), int(parts[1])
    if w <= 0 or h <= 0 or w > 7680 or h > 4320:
        raise argparse.ArgumentTypeError(f"Viewport out of range: {w}x{h}")
    return w, h


def _png_bytes_to_rgb(png: bytes, w: int, h: int) -> bytes:
    with Image.open(io.BytesIO(png)) as im:
        rgb = im.convert("RGB")
        if rgb.size != (w, h):
            rgb = rgb.resize((w, h), Image.NEAREST)
        return rgb.tobytes()


def diff_frames_exact(
    golden_frames: Sequence[bytes],
    actual_frames: Sequence[bytes],
    w: int,
    h: int,
    diff_png: Optional[Path] = None,
) -> Dict[str, Any]:
    """Compare decoded frame sequences pixel-by-pixel (`memcmp == 0`)."""
    n_g, n_a = len(golden_frames), len(actual_frames)
    report: Dict[str, Any] = {
        "golden_frames": n_g,
        "actual_frames": n_a,
        "viewport": [w, h],
        "bit_exact": True,
        "first_mismatch_frame": None,
        "mismatched_frames": 0,
        "changed_pixels": 0,
        "bbox": None,
        "diff_png": None,
    }
    if n_g != n_a:
        report["bit_exact"] = False
        report["reason"] = f"frame_count_mismatch ({n_g} vs {n_a})"

    shared = min(n_g, n_a)
    for idx in range(shared):
        g_raw, a_raw = golden_frames[idx], actual_frames[idx]
        if g_raw == a_raw:
            continue
        report["bit_exact"] = False
        report["mismatched_frames"] += 1
        if report["first_mismatch_frame"] is None:
            report["first_mismatch_frame"] = idx
            changed = 0
            x0, y0, x1, y1 = w, h, 0, 0
            out_buf = bytearray(a_raw) if diff_png is not None else None
            stride = w * 3
            for y in range(h):
                row_off = y * stride
                if g_raw[row_off : row_off + stride] == a_raw[row_off : row_off + stride]:
                    continue
                for x in range(w):
                    o = row_off + x * 3
                    if g_raw[o] != a_raw[o] or g_raw[o + 1] != a_raw[o + 1] or g_raw[o + 2] != a_raw[o + 2]:
                        changed += 1
                        if x < x0:
                            x0 = x
                        if y < y0:
                            y0 = y
                        if x > x1:
                            x1 = x
                        if y > y1:
                            y1 = y
                        if out_buf is not None:
                            out_buf[o] = 255
                            out_buf[o + 1] = 48
                            out_buf[o + 2] = 64
                    elif out_buf is not None:
                        out_buf[o] >>= 1
                        out_buf[o + 1] >>= 1
                        out_buf[o + 2] >>= 1
            report["changed_pixels"] = changed
            report["bbox"] = [x0, y0, x1, y1]
            if diff_png is not None and out_buf is not None:
                diff_png.parent.mkdir(parents=True, exist_ok=True)
                Image.frombytes("RGB", (w, h), bytes(out_buf)).save(diff_png)
                report["diff_png"] = str(diff_png)
    return report


def compare_xsv1_files(
    golden_path: Path,
    actual_path: Path,
    *,
    diff_png: Optional[Path] = None,
    native: Optional[XenoVideoNative] = None,
) -> Dict[str, Any]:
    eng = native or XenoVideoNative()
    g_frames, g_meta = unpack_xsv1(golden_path.read_bytes(), native=eng)
    a_frames, a_meta = unpack_xsv1(actual_path.read_bytes(), native=eng)
    if (g_meta["w"], g_meta["h"]) != (a_meta["w"], a_meta["h"]):
        return {
            "bit_exact": False,
            "reason": f"viewport_mismatch ({g_meta['w']}x{g_meta['h']} vs {a_meta['w']}x{a_meta['h']})",
            "golden_frames": len(g_frames),
            "actual_frames": len(a_frames),
        }
    rep = diff_frames_exact(g_frames, a_frames, g_meta["w"], g_meta["h"], diff_png=diff_png)
    rep["golden_sha256"] = g_meta["raw_sha256"]
    rep["actual_sha256"] = a_meta["raw_sha256"]
    return rep


def _inspect_xsv1(path: Path, native: Optional[XenoVideoNative] = None) -> Dict[str, Any]:
    data = path.read_bytes()
    magic, version, flags, w, h, fps_ms, n_frames, expected_sha = XSV1_HDR.unpack_from(data, 0)
    eng = native or XenoVideoNative()
    frames, meta = unpack_xsv1(data, native=eng)
    pos = XSV1_HDR.size
    types: Dict[str, int] = {}
    tmap = {0: "I", 1: "P", 2: "raw", 3: "skip", 4: "P4", 5: "I-LZ", 6: "P-LZ", 7: "I-LZT", 8: "P-LZT", 9: "P-SCRL"}
    for _ in range(n_frames):
        _, tile_len, _ = XVL_HDR.unpack_from(data, pos)
        pos += XVL_HDR.size
        tn = tmap.get(data[pos], str(data[pos]))
        types[tn] = types.get(tn, 0) + 1
        pos += tile_len
    raw_total = len(frames) * w * h * 3
    return {
        "file": str(path),
        "magic": magic.decode("ascii", errors="replace"),
        "version": version,
        "flags": flags,
        "viewport": [w, h],
        "fps": round(1000.0 / fps_ms, 2) if fps_ms else 0.0,
        "frames": n_frames,
        "xsv1_bytes": len(data),
        "raw_bytes": raw_total,
        "pct_raw": round(100.0 * len(data) / raw_total, 3) if raw_total else 0.0,
        "types": types,
        "healed_frames": meta["healed_frames"],
        "raw_sha256": expected_sha.hex(),
        "bit_exact": meta["bit_exact"],
    }


def _record_browser(args: argparse.Namespace) -> int:
    try:
        from playwright.sync_api import sync_playwright
    except ImportError:
        print("ERROR: playwright not installed (`pip install playwright`)", file=sys.stderr)
        return 2

    target = args.target
    if "://" not in target:
        target = Path(target).resolve().as_uri()
    w, h = args.viewport
    actions: List[Dict[str, Any]] = []
    if args.actions:
        actions = json.loads(Path(args.actions).read_text(encoding="utf-8"))

    eng = XenoVideoNative()
    frames: List[bytes] = []
    labels: List[str] = []
    errors: List[str] = []
    t0 = time.perf_counter()

    with sync_playwright() as p:
        launch_kw: Dict[str, Any] = {"headless": True}
        chrome_bin = Path("/usr/bin/google-chrome")
        if chrome_bin.is_file():
            launch_kw["executable_path"] = str(chrome_bin)
        browser = p.chromium.launch(**launch_kw)
        page = browser.new_page(viewport={"width": w, "height": h})
        page.on("pageerror", lambda exc: errors.append(str(exc)))
        page.goto(target, wait_until="domcontentloaded", timeout=30000)
        page.wait_for_timeout(args.wait_ms)

        def snap(label: str) -> None:
            frames.append(_png_bytes_to_rgb(page.screenshot(type="png"), w, h))
            labels.append(label)

        snap("initial")
        if actions:
            for i, act in enumerate(actions):
                kind = act.get("action", "")
                if kind == "scroll":
                    dy = int(act.get("dy", args.step_px))
                    page.evaluate("(dy) => window.scrollBy(0, dy)", dy)
                elif kind == "click":
                    page.click(act["selector"], timeout=5000)
                elif kind == "fill":
                    page.fill(act["selector"], str(act.get("value", "")), timeout=5000)
                elif kind == "press":
                    page.keyboard.press(act["key"])
                elif kind == "wait":
                    page.wait_for_timeout(int(act.get("ms", args.wait_ms)))
                else:
                    raise ValueError(f"Unsupported action: {kind!r}")
                page.wait_for_timeout(int(act.get("wait_ms", args.wait_ms)))
                snap(act.get("label", f"{kind}_{i}"))
        else:
            for i in range(args.scrolls):
                page.evaluate("(dy) => window.scrollBy(0, dy)", args.step_px)
                page.wait_for_timeout(args.wait_ms)
                snap(f"scroll_{i + 1}")
        browser.close()

    cap_ms = (time.perf_counter() - t0) * 1000.0
    blob, meta = pack_xsv1(frames, w, h, keyint=args.keyint, codec_mode="v2", native=eng)
    out_path = Path(args.out)
    out_path.parent.mkdir(parents=True, exist_ok=True)
    out_path.write_bytes(blob)

    res: Dict[str, Any] = {
        "out": str(out_path),
        "url": target,
        "viewport": [w, h],
        "frames": len(frames),
        "capture_ms": round(cap_ms, 2),
        "xsv1_bytes": len(blob),
        "raw_bytes": meta["raw_bytes"],
        "pct_raw": round(100.0 * len(blob) / meta["raw_bytes"], 3),
        "encode_ms": round(meta["encode_ms"], 2),
        "types": meta["type_counts"],
        "raw_sha256": meta["raw_sha256"],
        "page_errors": errors,
    }

    if args.arena_mib > 0:
        arena = XVMSwarmVisualArena(max_hot_bytes=int(args.arena_mib * 1048576), native=eng)
        sids = []
        for idx, (lbl, rgb) in enumerate(zip(labels, frames)):
            sids.append(arena.put_frame(lbl, rgb, w, h, utility=10.0 if idx == 0 else 1.0, pinned=(idx == 0)))
        ok = sum(1 for sid, rgb in zip(sids, frames) if hashlib.sha256(arena.restore_frame(sid)).digest() == hashlib.sha256(rgb).digest())
        res["arena"] = {"stats": arena.stats(), "sha256_ok": f"{ok}/{len(sids)}"}

    if args.preview_dir:
        prev = materialize_preview(frames, w, h, Path(args.preview_dir), out_path.stem, labels=labels)
        res["preview"] = {k: str(v) for k, v in prev.items() if isinstance(v, Path)}

    print(json.dumps(res, indent=2))
    return 0


def main(argv: Optional[Sequence[str]] = None) -> int:
    ap = argparse.ArgumentParser(description="Playwright lossless visual recorder & golden-master diff (XSV1 v2)")
    sub = ap.add_subparsers(dest="cmd", required=True)

    p_rec = sub.add_parser("record", help="Capture URL/HTML sequence into XSV1 v2")
    p_rec.add_argument("target", help="URL or local HTML file path")
    p_rec.add_argument("out", help="Output .xsv1 path")
    p_rec.add_argument("--viewport", type=parse_viewport, default=(1280, 720))
    p_rec.add_argument("--scrolls", type=int, default=6)
    p_rec.add_argument("--step-px", type=int, default=420)
    p_rec.add_argument("--wait-ms", type=int, default=120)
    p_rec.add_argument("--keyint", type=int, default=30)
    p_rec.add_argument("--actions", help="Optional JSON action script path")
    p_rec.add_argument("--arena-mib", type=float, default=0.0, help="Replay through XVMSwarmVisualArena hot-RAM cap")
    p_rec.add_argument("--preview-dir", help="Optional preview output dir (PNG/sheet/GIF)")

    p_cmp = sub.add_parser("compare", help="Bit-exact golden-master comparison of two .xsv1 files")
    p_cmp.add_argument("golden", type=Path)
    p_cmp.add_argument("actual", type=Path)
    p_cmp.add_argument("--diff-png", type=Path)
    p_cmp.add_argument("--json-out", type=Path)

    p_info = sub.add_parser("info", help="Verify CRC32C and inspect an .xsv1 recording")
    p_info.add_argument("file", type=Path)

    args = ap.parse_args(argv)
    if args.cmd == "record":
        return _record_browser(args)
    if args.cmd == "compare":
        rep = compare_xsv1_files(args.golden, args.actual, diff_png=args.diff_png)
        txt = json.dumps(rep, indent=2)
        if args.json_out:
            args.json_out.write_text(txt + "\n", encoding="utf-8")
        print(txt)
        return 0 if rep["bit_exact"] else 1
    if args.cmd == "info":
        print(json.dumps(_inspect_xsv1(args.file), indent=2))
        return 0
    return 2


if __name__ == "__main__":
    raise SystemExit(main())
