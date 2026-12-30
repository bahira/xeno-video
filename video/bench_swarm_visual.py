#!/usr/bin/env python3
"""Full granular benchmark for the XENO Visual Swarm Context Protocol.

Captures 4 REAL 1280x720 multi-frame UI sequences (44 frames = 121.65 MiB raw)
from local XENO dashboards served over an ephemeral `127.0.0.1:0` HTTP server
using headless Google Chrome + Playwright, then benchmarks:
  1. Raw RGB24
  2. PNG (level=6, per-frame)
  3. PNG (level=9, optimize, per-frame)
  4. WebP Lossless (per-frame)
  5. Animated WebP (lossless)
  6. Animated GIF (Pillow 256-color, optimize) — exact PSNR / altered pixel %
  7. XENO-Video `.xv` standard (Mode 3 + P-delta + skip)
  8. XENO-Video `.xv` adaptive (+ Type-4 MED plane delta)
  9. `XSV1` (`.xv` adaptive + `XVL1` CRC32C Lazarus) & `XSV1 + zlib`
Plus:
  - `XVL1` Lazarus 4-byte scattered GF(2) self-healing latency & blind 1-byte heal
  - `XVM v5` (`XVMSwarmVisualArena` bounded-RAM sweep: 2 / 4 / 8 MiB hot caps)
  - `XVM v3` (`xeno-osfs` `libxenofs.so` `LD_PRELOAD` `XN2G` lazy compressed VFS)
"""
from __future__ import annotations

import argparse
from functools import partial
import hashlib
from http.server import SimpleHTTPRequestHandler, ThreadingHTTPServer
from io import BytesIO
import json
import math
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import threading
import time
from typing import Any, Dict, List, Optional, Sequence, Tuple
import zlib

from PIL import Image

VIDEO_DIR = Path(__file__).resolve().parent
REPO_ROOT = VIDEO_DIR.parent
BAHIRA_ROOT = REPO_ROOT.parent
if str(VIDEO_DIR) not in sys.path:
    sys.path.insert(0, str(VIDEO_DIR))

from xeno_swarm_visual import (  # noqa: E402
    FRAME_TYPE_NAMES,
    XSV1_HDR,
    XVL_HDR,
    XenoVideoNative,
    XVMSwarmVisualArena,
    capture_ui_sequence,
    format_board_summary,
    materialize_preview,
    pack_xsv1,
    unpack_xsv1,
)

WORKLOADS: List[Dict[str, Any]] = [
    {
        "stem": "superspear_pulse_v2",
        "path": "superspear/docs/dashboard.html",
        "actions": [
            {"label": "01_landing", "wait_ms": 600},
            {"label": "02_scroll_400", "scroll_y": 400, "wait_ms": 250},
            {"label": "03_scroll_400_hold", "wait_ms": 180},
            {"label": "04_click_tab2", "eval": "(() => { const b = document.querySelectorAll('nav button, .nav-btn, [data-tab]')[1]; if (b) b.click(); })()", "wait_ms": 300},
            {"label": "05_click_tab3", "eval": "(() => { const b = document.querySelectorAll('nav button, .nav-btn, [data-tab]')[2]; if (b) b.click(); })()", "wait_ms": 300},
            {"label": "06_click_tab4", "eval": "(() => { const b = document.querySelectorAll('nav button, .nav-btn, [data-tab]')[3]; if (b) b.click(); })()", "wait_ms": 300},
            {"label": "07_scroll_900", "scroll_y": 900, "wait_ms": 220},
            {"label": "08_scroll_900_hold", "wait_ms": 180},
            {"label": "09_click_tab1", "eval": "(() => { const b = document.querySelectorAll('nav button, .nav-btn, [data-tab]')[0]; if (b) b.click(); })()", "wait_ms": 280},
            {"label": "10_scroll_top", "scroll_y": 0, "wait_ms": 220},
            {"label": "11_scroll_1400", "scroll_y": 1400, "wait_ms": 220},
            {"label": "12_reset_top", "scroll_y": 0, "wait_ms": 200},
        ],
    },
    {
        "stem": "xeno_xpv4_lab",
        "path": "xeno/docs/index.html",
        "actions": [
            {"label": "01_hero_dark", "wait_ms": 350},
            {"label": "02_hero_hold", "wait_ms": 150},
            {"label": "03_xpv4_needles", "eval": "document.getElementById('labs')?.scrollIntoView({behavior:'instant'})", "wait_ms": 250},
            {"label": "04_xpv4_gauss", "click": "[data-dist='gauss']", "wait_ms": 220},
            {"label": "05_xpv4_uniform", "click": "[data-dist='uniform']", "wait_ms": 220},
            {"label": "06_xpv4_needles2", "click": "[data-dist='needles']", "wait_ms": 220},
            {"label": "07_stack_2026_12_22", "eval": "document.getElementById('stack-2026-12-22')?.scrollIntoView({behavior:'instant'})", "wait_ms": 240},
            {"label": "08_stack_hold", "wait_ms": 150},
            {"label": "09_theme_light", "click": "#themeToggle", "wait_ms": 240},
            {"label": "10_theme_light_labs", "eval": "document.getElementById('labs')?.scrollIntoView({behavior:'instant'})", "wait_ms": 220},
            {"label": "11_theme_dark_back", "click": "#themeToggle", "wait_ms": 220},
            {"label": "12_limits_footer", "eval": "document.getElementById('limits')?.scrollIntoView({behavior:'instant'})", "wait_ms": 220},
        ],
    },
    {
        "stem": "spearvm_ternlog",
        "path": "SpearVM/docs/index.html",
        "actions": [
            {"label": "01_hero_dark", "wait_ms": 350},
            {"label": "02_ternlog_lab", "eval": "document.getElementById('ternlog-lab')?.scrollIntoView({behavior:'instant'})", "wait_ms": 250},
            {"label": "03_imm_preset_2", "eval": "(() => { const b = document.querySelectorAll('[data-imm]')[1]; if (b) b.click(); })()", "wait_ms": 220},
            {"label": "04_imm_preset_3", "eval": "(() => { const b = document.querySelectorAll('[data-imm]')[2]; if (b) b.click(); })()", "wait_ms": 220},
            {"label": "05_imm_preset_hold", "wait_ms": 150},
            {"label": "06_bench_ternlog", "eval": "document.getElementById('benchmarks')?.scrollIntoView({behavior:'instant'})", "wait_ms": 240},
            {"label": "07_bench_spur64", "click": "[data-sb='spur64']", "wait_ms": 220},
            {"label": "08_bench_kan", "click": "[data-sb='kan']", "wait_ms": 220},
            {"label": "09_loop_lflash", "eval": "document.getElementById('loop-lflash')?.scrollIntoView({behavior:'instant'})", "wait_ms": 240},
            {"label": "10_theme_light", "click": "#themeToggle", "wait_ms": 240},
            {"label": "11_theme_dark", "click": "#themeToggle", "wait_ms": 220},
            {"label": "12_limits_footer", "eval": "document.getElementById('limits')?.scrollIntoView({behavior:'instant'})", "wait_ms": 220},
        ],
    },
    {
        "stem": "studio_hub",
        "path": "bahira.github.io/index.html",
        "actions": [
            {"label": "01_boot_studio", "wait_ms": 800},
            {"label": "02_wb_02", "eval": "(() => { const b = document.querySelector('[data-wb=\"wb-kernels\"], [data-target=\"wb-kernels\"], .rail button:nth-of-type(2)'); if (b) b.click(); })()", "wait_ms": 300},
            {"label": "03_wb_03", "eval": "(() => { const b = document.querySelector('[data-wb=\"wb-olap\"], .rail button:nth-of-type(3)'); if (b) b.click(); })()", "wait_ms": 300},
            {"label": "04_wb_04", "eval": "(() => { const b = document.querySelector('[data-wb=\"wb-xvm\"], .rail button:nth-of-type(4)'); if (b) b.click(); })()", "wait_ms": 300},
            {"label": "05_wb_hold", "wait_ms": 180},
            {"label": "06_ledger_scroll", "eval": "document.getElementById('ledger')?.scrollIntoView({behavior:'instant'})", "wait_ms": 280},
            {"label": "07_theme_toggle", "eval": "document.getElementById('themeBtn')?.click()", "wait_ms": 260},
            {"label": "08_theme_restore", "eval": "document.getElementById('themeBtn')?.click()", "wait_ms": 220},
        ],
    },
]


class _QuietHandler(SimpleHTTPRequestHandler):
    def log_message(self, format: str, *args: Any) -> None:  # noqa: A002
        return


def _start_http_server(root: Path) -> Tuple[ThreadingHTTPServer, str]:
    handler = partial(_QuietHandler, directory=str(root))
    srv = ThreadingHTTPServer(("127.0.0.1", 0), handler)
    port = srv.server_address[1]
    t = threading.Thread(target=srv.serve_forever, daemon=True)
    t.start()
    return srv, f"http://127.0.0.1:{port}"


def _pct(vals: Sequence[float], q: float) -> float:
    if not vals:
        return 0.0
    s = sorted(vals)
    idx = min(len(s) - 1, max(0, int(round(q * (len(s) - 1)))))
    return s[idx]


def _agg_diff(native: XenoVideoNative, srcs: Sequence[bytes], dsts: Sequence[bytes], w: int, h: int) -> Dict[str, Any]:
    total_sse = 0
    max_abs = 0
    total_changed = 0
    n_pix_total = len(srcs) * w * h
    for a, b in zip(srcs, dsts):
        st = native.rgb_diff_stats(a, b, w, h)
        total_sse += st["sse"]
        if st["max_abs_err"] > max_abs:
            max_abs = st["max_abs_err"]
        total_changed += st["changed_pixels"]
    if total_sse == 0:
        return {
            "bit_exact": True,
            "psnr_db": None,
            "psnr_label": "inf",
            "max_abs_err": 0,
            "changed_pct": 0.0,
        }
    mse = total_sse / float(n_pix_total * 3)
    psnr = 10.0 * math.log10((255.0 * 255.0) / mse)
    return {
        "bit_exact": False,
        "psnr_db": round(psnr, 3),
        "psnr_label": f"{psnr:.2f} dB",
        "max_abs_err": max_abs,
        "changed_pct": round(100.0 * total_changed / float(n_pix_total), 4),
    }


def _row_metrics(
    name: str,
    n_bytes: int,
    raw_bytes: int,
    n_frames: int,
    enc_ms: float,
    dec_ms: float,
    diff: Dict[str, Any],
    extra: Optional[Dict[str, Any]] = None,
) -> Dict[str, Any]:
    raw_mib = raw_bytes / 1048576.0
    row: Dict[str, Any] = {
        "pipeline": name,
        "bytes": int(n_bytes),
        "pct_raw": round(100.0 * n_bytes / float(raw_bytes), 3),
        "ratio_x": round(raw_bytes / float(max(1, n_bytes)), 3),
        "enc_ms_total": round(enc_ms, 2),
        "enc_ms_frame": round(enc_ms / float(max(1, n_frames)), 2),
        "enc_mib_s": round(raw_mib / max(1e-9, enc_ms / 1000.0), 2),
        "dec_ms_total": round(dec_ms, 2),
        "dec_ms_frame": round(dec_ms / float(max(1, n_frames)), 2),
        "dec_mib_s": round(raw_mib / max(1e-9, dec_ms / 1000.0), 2),
        **diff,
    }
    if extra:
        row.update(extra)
    return row


def benchmark_workload(
    native: XenoVideoNative,
    stem: str,
    frames: Sequence[bytes],
    w: int,
    h: int,
) -> Tuple[List[Dict[str, Any]], bytes, Dict[str, Any], Dict[str, Any]]:
    raw_bytes = len(frames) * w * h * 3
    n_frames = len(frames)
    imgs = [Image.frombytes("RGB", (w, h), f) for f in frames]
    rows: List[Dict[str, Any]] = []

    # 1. Raw RGB24 baseline
    t0 = time.perf_counter()
    raw_blob = b"".join(frames)
    enc_raw = (time.perf_counter() - t0) * 1000.0
    t0 = time.perf_counter()
    frame_sz = w * h * 3
    raw_dec = [raw_blob[i * frame_sz : (i + 1) * frame_sz] for i in range(n_frames)]
    dec_raw = (time.perf_counter() - t0) * 1000.0
    rows.append(_row_metrics("Raw RGB24", raw_bytes, raw_bytes, n_frames, enc_raw, dec_raw, _agg_diff(native, frames, raw_dec, w, h)))

    # 2. PNG level=6 per-frame
    blobs = []
    t0 = time.perf_counter()
    for im in imgs:
        bio = BytesIO()
        im.save(bio, format="PNG", compress_level=6)
        blobs.append(bio.getvalue())
    enc_ms = (time.perf_counter() - t0) * 1000.0
    t0 = time.perf_counter()
    dec = [Image.open(BytesIO(b)).convert("RGB").tobytes() for b in blobs]
    dec_ms = (time.perf_counter() - t0) * 1000.0
    rows.append(_row_metrics("PNG (lvl=6, frame)", sum(len(b) for b in blobs), raw_bytes, n_frames, enc_ms, dec_ms, _agg_diff(native, frames, dec, w, h)))

    # 3. PNG level=9 optimize per-frame
    blobs = []
    t0 = time.perf_counter()
    for im in imgs:
        bio = BytesIO()
        im.save(bio, format="PNG", compress_level=9, optimize=True)
        blobs.append(bio.getvalue())
    enc_ms = (time.perf_counter() - t0) * 1000.0
    t0 = time.perf_counter()
    dec = [Image.open(BytesIO(b)).convert("RGB").tobytes() for b in blobs]
    dec_ms = (time.perf_counter() - t0) * 1000.0
    rows.append(_row_metrics("PNG (lvl=9 opt, frame)", sum(len(b) for b in blobs), raw_bytes, n_frames, enc_ms, dec_ms, _agg_diff(native, frames, dec, w, h)))

    # 4. WebP lossless per-frame
    blobs = []
    t0 = time.perf_counter()
    for im in imgs:
        bio = BytesIO()
        im.save(bio, format="WEBP", lossless=True, quality=100, method=4)
        blobs.append(bio.getvalue())
    enc_ms = (time.perf_counter() - t0) * 1000.0
    t0 = time.perf_counter()
    dec = [Image.open(BytesIO(b)).convert("RGB").tobytes() for b in blobs]
    dec_ms = (time.perf_counter() - t0) * 1000.0
    rows.append(_row_metrics("WebP lossless (frame)", sum(len(b) for b in blobs), raw_bytes, n_frames, enc_ms, dec_ms, _agg_diff(native, frames, dec, w, h)))

    # 5. Animated WebP lossless (libwebp coalesces identical consecutive frames; expand back for exact timeline parity)
    bio = BytesIO()
    t0 = time.perf_counter()
    imgs[0].save(
        bio, format="WEBP", save_all=True, append_images=imgs[1:],
        lossless=True, quality=100, method=4, duration=500, loop=0,
        minimize_size=False, allow_mixed=False,
    )
    awebp = bio.getvalue()
    enc_ms = (time.perf_counter() - t0) * 1000.0
    t0 = time.perf_counter()
    unique_idx = [i for i in range(n_frames) if i == 0 or frames[i] != frames[i - 1]]
    with Image.open(BytesIO(awebp)) as im_w:
        seq_n = getattr(im_w, "n_frames", 1)
        stored = []
        for i in range(seq_n):
            im_w.seek(i)
            stored.append(im_w.convert("RGB").tobytes())
        if seq_n == len(unique_idx):
            dec = []
            for pos in range(seq_n):
                end = unique_idx[pos + 1] if (pos + 1) < seq_n else n_frames
                rep = end - unique_idx[pos]
                dec.extend([stored[pos]] * rep)
        else:
            dec = list(stored)
            while len(dec) < n_frames:
                dec.append(dec[-1])
            dec = dec[:n_frames]
    dec_ms = (time.perf_counter() - t0) * 1000.0
    rows.append(_row_metrics(
        "Anim WebP (lossless)", len(awebp), raw_bytes, n_frames, enc_ms, dec_ms,
        _agg_diff(native, frames, dec, w, h),
        {"stored_frames": seq_n},
    ))

    # 6. Animated GIF (256-color full-res, optimize) — quantify lossy distortion honestly!
    bio = BytesIO()
    t0 = time.perf_counter()
    qframes = [im.quantize(colors=256) for im in imgs]
    qframes[0].save(
        bio, format="GIF", save_all=True, append_images=qframes[1:],
        duration=500, loop=0, optimize=True,
    )
    agif = bio.getvalue()
    enc_ms = (time.perf_counter() - t0) * 1000.0
    t0 = time.perf_counter()
    with Image.open(BytesIO(agif)) as im_g:
        dec = []
        seq_n = getattr(im_g, "n_frames", 1)
        for i in range(seq_n):
            im_g.seek(i)
            dur = int(im_g.info.get("duration", 500) or 500)
            rep = max(1, int(round(dur / 500.0)))
            fb = im_g.convert("RGB").tobytes()
            dec.extend([fb] * rep)
        while len(dec) < n_frames:
            dec.append(dec[-1])
        dec = dec[:n_frames]
    dec_ms = (time.perf_counter() - t0) * 1000.0
    rows.append(_row_metrics("Anim GIF (256c, full)", len(agif), raw_bytes, n_frames, enc_ms, dec_ms, _agg_diff(native, frames, dec, w, h)))

    # 7. XENO-Video .xv standard (Mode 3 + P-delta + skip)
    t0 = time.perf_counter()
    prev = None
    xv_std_payloads = []
    std_types: Dict[str, int] = {}
    for idx, f in enumerate(frames):
        ref = None if idx % 30 == 0 else prev
        p = native.encode_frame(f, w, h, ref, adaptive_plane=False)
        tn = FRAME_TYPE_NAMES.get(p[0], str(p[0]))
        std_types[tn] = std_types.get(tn, 0) + 1
        xv_std_payloads.append(p)
        prev = f
    enc_ms = (time.perf_counter() - t0) * 1000.0
    t0 = time.perf_counter()
    dec = []
    prev = None
    for p in xv_std_payloads:
        ref = prev if p[0] in (1, 3, 4) else None
        o = native.decode_frame(p, w, h, ref)
        dec.append(o)
        prev = o
    dec_ms = (time.perf_counter() - t0) * 1000.0
    rows.append(_row_metrics(
        "XENO .xv (std)",
        sum(len(p) for p in xv_std_payloads),
        raw_bytes, n_frames, enc_ms, dec_ms,
        _agg_diff(native, frames, dec, w, h),
        {"type_counts": std_types},
    ))

    # 8. XENO-Video .xv adaptive (+ Type-4 MED plane delta)
    t0 = time.perf_counter()
    prev = None
    xv_adp_payloads = []
    adp_types: Dict[str, int] = {}
    for idx, f in enumerate(frames):
        ref = None if idx % 30 == 0 else prev
        p = native.encode_frame(f, w, h, ref, adaptive_plane=True)
        tn = FRAME_TYPE_NAMES.get(p[0], str(p[0]))
        adp_types[tn] = adp_types.get(tn, 0) + 1
        xv_adp_payloads.append(p)
        prev = f
    enc_ms = (time.perf_counter() - t0) * 1000.0
    t0 = time.perf_counter()
    dec = []
    prev = None
    for p in xv_adp_payloads:
        ref = prev if p[0] in (1, 3, 4) else None
        o = native.decode_frame(p, w, h, ref)
        dec.append(o)
        prev = o
    dec_ms = (time.perf_counter() - t0) * 1000.0
    rows.append(_row_metrics(
        "XENO .xv (adaptive)",
        sum(len(p) for p in xv_adp_payloads),
        raw_bytes, n_frames, enc_ms, dec_ms,
        _agg_diff(native, frames, dec, w, h),
        {"type_counts": adp_types},
    ))

    # 9a. XSV1 (.xv adaptive + XVL1 CRC32C Lazarus)
    xsv1_blob, xsv1_meta = pack_xsv1(frames, w, h, keyint=30, adaptive_plane=True, native=native)
    xsv1_dec, xsv1_dec_meta = unpack_xsv1(xsv1_blob, native=native)
    rows.append(_row_metrics(
        "XSV1 (.xv + XVL1)",
        len(xsv1_blob),
        raw_bytes, n_frames,
        xsv1_meta["encode_ms"], xsv1_dec_meta["decode_ms"],
        _agg_diff(native, frames, xsv1_dec, w, h),
        {"type_counts": xsv1_meta["type_counts"]},
    ))

    # 9b. XSV1 + zlib (level=6)
    t0 = time.perf_counter()
    xsv1_z = zlib.compress(xsv1_blob, level=6)
    z_enc_ms = xsv1_meta["encode_ms"] + (time.perf_counter() - t0) * 1000.0
    t0 = time.perf_counter()
    xsv1_un = zlib.decompress(xsv1_z)
    z_dec_frames, z_dec_meta = unpack_xsv1(xsv1_un, native=native)
    z_dec_ms = (time.perf_counter() - t0) * 1000.0
    rows.append(_row_metrics(
        "XSV1 + zlib-6",
        len(xsv1_z),
        raw_bytes, n_frames,
        z_enc_ms, z_dec_ms,
        _agg_diff(native, frames, z_dec_frames, w, h),
    ))

    # 9c. XENO-Video .xv v2 (Mode 3 + pure-C99 SubGreen/MED/LZ77 types 5/6)
    t0 = time.perf_counter()
    prev = None
    xv2_payloads = []
    v2_types: Dict[str, int] = {}
    for idx, f in enumerate(frames):
        ref = None if idx % 30 == 0 else prev
        p = native.encode_frame(f, w, h, ref, adaptive_plane=False, v2=True)
        tn = FRAME_TYPE_NAMES.get(p[0], str(p[0]))
        v2_types[tn] = v2_types.get(tn, 0) + 1
        xv2_payloads.append(p)
        prev = f
    v2_enc_ms = (time.perf_counter() - t0) * 1000.0
    t0 = time.perf_counter()
    dec2 = []
    prev = None
    for p in xv2_payloads:
        ref = prev if p[0] in (1, 3, 4, 6, 8, 9) else None
        o = native.decode_frame(p, w, h, ref)
        dec2.append(o)
        prev = o
    v2_dec_ms = (time.perf_counter() - t0) * 1000.0
    rows.append(_row_metrics(
        "XENO .xv v2 (LZ+tANS)",
        sum(len(p) for p in xv2_payloads),
        raw_bytes, n_frames, v2_enc_ms, v2_dec_ms,
        _agg_diff(native, frames, dec2, w, h),
        {"type_counts": v2_types},
    ))

    # 9d. XSV1 v2 (.xv2 + XVL1 CRC32C Lazarus)
    xsv2_blob, xsv2_meta = pack_xsv1(frames, w, h, keyint=30, adaptive_plane=False, codec_mode="v2", native=native)
    xsv2_dec, xsv2_dec_meta = unpack_xsv1(xsv2_blob, native=native)
    rows.append(_row_metrics(
        "XSV1 v2 (.xv2 + XVL1)",
        len(xsv2_blob),
        raw_bytes, n_frames,
        xsv2_meta["encode_ms"], xsv2_dec_meta["decode_ms"],
        _agg_diff(native, frames, xsv2_dec, w, h),
        {"type_counts": xsv2_meta["type_counts"]},
    ))

    # Lazarus GF(2) self-healing benchmark on frame 0 payload of this workload
    f0_hdr = XVL_HDR.unpack_from(xsv1_blob, XSV1_HDR.size)
    f0_start = XSV1_HDR.size + XVL_HDR.size
    f0_len = f0_hdr[1]
    f0_payload = xsv1_blob[f0_start : f0_start + f0_len]

    heal4_lats: List[float] = []
    heal4_ok = 0
    for trial in range(10):
        c = bytearray(f0_payload)
        offs = [
            (trial * 13 + 5) % f0_len,
            (trial * 37 + f0_len // 4) % f0_len,
            (trial * 53 + f0_len // 2) % f0_len,
            (trial * 71 + (3 * f0_len) // 4) % f0_len,
        ]
        # Ensure 4 unique offsets
        offs = list(dict.fromkeys(offs))
        while len(offs) < 4:
            cand = (offs[-1] + 17) % f0_len
            if cand not in offs:
                offs.append(cand)
        for o in offs:
            c[o] ^= (0x35 + trial) & 0xFF
        t0 = time.perf_counter()
        ok, healed = native.heal_at(bytes(c), f0_hdr, offs)
        heal4_lats.append((time.perf_counter() - t0) * 1000.0)
        if ok and healed == f0_payload:
            heal4_ok += 1

    # Single-byte blind heal (unknown offset)
    cb = bytearray(f0_payload)
    blind_off = min(f0_len - 1, f0_len // 3)
    cb[blind_off] ^= 0x7E
    t0 = time.perf_counter()
    blind_ok, blind_healed, found_off = native.heal_1byte_blind(bytes(cb), f0_hdr)
    blind_ms = (time.perf_counter() - t0) * 1000.0

    lazarus = {
        "stem": stem,
        "tile_bytes": f0_len,
        "heal4_trials": 10,
        "heal4_ok": heal4_ok,
        "heal4_p50_ms": round(_pct(heal4_lats, 0.50), 3),
        "heal4_p95_ms": round(_pct(heal4_lats, 0.95), 3),
        "heal4_max_ms": round(max(heal4_lats), 3),
        "blind1_ok": bool(blind_ok and blind_healed == f0_payload and found_off == blind_off),
        "blind1_ms": round(blind_ms, 3),
    }

    return rows, xsv1_blob, xsv1_meta, lazarus


def benchmark_xvm_v5(
    native: XenoVideoNative,
    all_frames: Sequence[Tuple[str, bytes, int, int, bool]],
) -> List[Dict[str, Any]]:
    results: List[Dict[str, Any]] = []
    for cap_mib in (2, 4, 8):
        cap_bytes = cap_mib * 1024 * 1024
        # Keep only the first frame (0) of the first workload pinned so cap=2MiB isn't oversubscribed by 4*2.64MiB!
        # Wait: one 1280x720 RGB24 frame is 2.637 MiB! So for 2 MiB budget test, pin=False except when cap >= 4 MiB.
        arena = XVMSwarmVisualArena(max_hot_bytes=cap_bytes, use_zlib=True, native=native)
        sids: List[int] = []
        raw_map: Dict[int, bytes] = {}
        t0 = time.perf_counter()
        for idx, (lbl, rgb, w, h, is_kf) in enumerate(all_frames):
            # Pin keyframe #0 when budget fits >= 1 uncompressed frame (4 MiB / 8 MiB).
            pin_flag = (idx == 0 and cap_bytes >= w * h * 3)
            sid = arena.put_frame(lbl, rgb, w, h, utility=10.0 if is_kf else 1.0, pinned=pin_flag)
            sids.append(sid)
            raw_map[sid] = rgb
        ingest_ms = (time.perf_counter() - t0) * 1000.0

        sha_ok = 0
        for sid in sids:
            got = arena.restore_frame(sid)
            if got == raw_map[sid]:
                sha_ok += 1

        st = arena.stats()
        st.update({
            "cap_mib": cap_mib,
            "ingest_ms": round(ingest_ms, 2),
            "sha256_ok": sha_ok,
            "sha256_total": len(sids),
            "hot_reduction_x": round(st["hot_reduction_x"], 2),
            "cold_ratio": round(st["cold_ratio"], 4),
            "total_footprint_ratio": round(st["total_footprint_ratio"], 4),
            "restore_p50_ms": round(st["restore_p50_ms"], 3),
            "restore_p95_ms": round(st["restore_p95_ms"], 3),
            "restore_max_ms": round(st["restore_max_ms"], 3),
        })
        results.append(st)
    return results


def benchmark_xvm_v3(
    raw_tape: bytes,
    xsv1_all: bytes,
    tmp_dir: Path,
) -> Dict[str, Any]:
    osfs_dir = BAHIRA_ROOT / "xeno-osfs" / "osfs"
    if not (osfs_dir / "libxenofs.c").is_file() or not (osfs_dir / "xenofs_pack.c").is_file():
        print("[xvm-v3]  Skipped (optional sibling repo xeno-osfs not present)")
        return {"status": "skipped", "reason": f"missing sibling sources under {osfs_dir}"}
    libxenofs_so = tmp_dir / "libxenofs.so"
    packer_bin = tmp_dir / "xenofs_pack"
    reader_bin = tmp_dir / "xvm3_reader"

    subprocess.run([
        "gcc", "-O2", "-mavx2", "-mbmi2", "-mfma", "-fopenmp",
        "-shared", "-fPIC", str(osfs_dir / "libxenofs.c"),
        "-o", str(libxenofs_so), "-ldl", "-lm",
    ], check=True)
    subprocess.run([
        "gcc", "-O3", "-mavx2", "-mbmi2", "-mfma",
        str(osfs_dir / "xenofs_pack.c"),
        "-o", str(packer_bin), "-lm",
    ], check=True)

    reader_c = tmp_dir / "xvm3_reader.c"
    reader_c.write_text(r'''
#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <time.h>

static uint64_t fnv1a64(uint64_t h, const uint8_t *p, size_t n) {
    for (size_t i = 0; i < n; i++) { h ^= p[i]; h *= 1099511628211ULL; }
    return h;
}
static double now_ms(void) {
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000.0 + ts.tv_nsec * 1e-6;
}
static long read_status_kb(const char *key) {
    FILE *f = fopen("/proc/self/status", "r");
    if (!f) return -1;
    char line[256]; long val = -1; size_t kl = strlen(key);
    while (fgets(line, sizeof(line), f)) {
        if (strncmp(line, key, kl) == 0) { val = strtol(line + kl, NULL, 10); break; }
    }
    fclose(f); return val;
}
int main(int argc, char **argv) {
    if (argc < 2) return 2;
    double t0 = now_ms();
    FILE *f = fopen(argv[1], "rb");
    if (!f) { perror("fopen"); return 1; }
    uint8_t *buf = (uint8_t *)malloc(1048576);
    if (!buf) return 3;
    uint64_t h = 14695981039346656037ULL;
    size_t total = 0, r;
    while ((r = fread(buf, 1, 1048576, f)) > 0) {
        h = fnv1a64(h, buf, r);
        total += r;
    }
    fclose(f);
    double ms = now_ms() - t0;
    printf("{\"bytes\":%zu,\"ms\":%.2f,\"fnv\":\"%016llx\",\"vmhwm_kb\":%ld,\"vmrss_kb\":%ld}\n",
           total, ms, (unsigned long long)h, read_status_kb("VmHWM:"), read_status_kb("VmRSS:"));
    free(buf);
    return 0;
}
''', encoding="utf-8")
    subprocess.run(["gcc", "-O2", str(reader_c), "-o", str(reader_bin)], check=True)

    out: Dict[str, Any] = {}
    for name, data in [("raw_rgb_tape", raw_tape), ("xsv1_bundle", xsv1_all)]:
        raw_path = tmp_dir / f"{name}.bin"
        xeno_path = tmp_dir / f"{name}.bin.xeno"
        raw_path.write_bytes(data)

        t0 = time.perf_counter()
        subprocess.run([str(packer_bin), str(raw_path), str(xeno_path), "-g"], check=True, stdout=subprocess.DEVNULL)
        pack_ms = (time.perf_counter() - t0) * 1000.0
        packed_bytes = xeno_path.stat().st_size

        # Baseline direct read before deleting raw_path
        direct_res = json.loads(subprocess.check_output([str(reader_bin), str(raw_path)], text=True))
        raw_path.unlink()  # Delete raw file so XVM v3 MUST serve it purely from .xeno!

        env = dict(**{k: v for k, v in __import__("os").environ.items()})
        env["LD_PRELOAD"] = str(libxenofs_so)
        env["XENO_OS_LAZY_MIN"] = "0"
        env["XENO_OS_LAZY_WINDOW_MB"] = "4"
        lazy_res = json.loads(subprocess.check_output([str(reader_bin), str(raw_path)], env=env, text=True))

        out[name] = {
            "raw_bytes": len(data),
            "xn2g_bytes": packed_bytes,
            "xn2g_pct_raw": round(100.0 * packed_bytes / float(len(data)), 2),
            "pack_ms": round(pack_ms, 2),
            "direct_read_ms": direct_res["ms"],
            "direct_vmhwm_kb": direct_res["vmhwm_kb"],
            "xvm3_lazy_read_ms": lazy_res["ms"],
            "xvm3_vmhwm_kb": lazy_res["vmhwm_kb"],
            "xvm3_vmrss_kb": lazy_res["vmrss_kb"],
            "xvm3_mib_s": round((len(data) / 1048576.0) / max(1e-9, lazy_res["ms"] / 1000.0), 2),
            "fnv_match": direct_res["fnv"] == lazy_res["fnv"],
            "fnv": lazy_res["fnv"],
        }
        xeno_path.unlink(missing_ok=True)
    return out


def aggregate_rows(all_wl_rows: Dict[str, List[Dict[str, Any]]], total_raw: int, total_frames: int) -> List[Dict[str, Any]]:
    names = [r["pipeline"] for r in next(iter(all_wl_rows.values()))]
    agg: List[Dict[str, Any]] = []
    for name in names:
        matching = [r for rows in all_wl_rows.values() for r in rows if r["pipeline"] == name]
        tot_bytes = sum(r["bytes"] for r in matching)
        tot_enc = sum(r["enc_ms_total"] for r in matching)
        tot_dec = sum(r["dec_ms_total"] for r in matching)
        exact = all(r["bit_exact"] for r in matching)
        max_abs = max(r["max_abs_err"] for r in matching)
        changed_avg = sum(r["changed_pct"] for r in matching) / float(len(matching))
        if exact:
            psnr_lbl = "inf"
            psnr_db = None
        else:
            psnr_db = round(sum(r["psnr_db"] for r in matching if r["psnr_db"] is not None) / len(matching), 2)
            psnr_lbl = f"{psnr_db:.2f} dB"
        agg.append(_row_metrics(
            name, tot_bytes, total_raw, total_frames, tot_enc, tot_dec,
            {
                "bit_exact": exact,
                "psnr_db": psnr_db,
                "psnr_label": psnr_lbl,
                "max_abs_err": max_abs,
                "changed_pct": round(changed_avg, 3),
            },
        ))
    return agg


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--out-dir", required=True, help="Directory for PNG/GIF previews, .xsv1 bundles, and JSON report")
    ap.add_argument("--viewport", default="1280x720")
    ap.add_argument("--root", default=str(BAHIRA_ROOT), help="Root directory serving workload HTML files")
    args = ap.parse_args()

    vw, vh = [int(x) for x in args.viewport.lower().split("x", 1)]
    out_dir = Path(args.out_dir)
    out_dir.mkdir(parents=True, exist_ok=True)
    native = XenoVideoNative()

    srv, base_url = _start_http_server(Path(args.root))
    tmp_dir = Path(tempfile.mkdtemp(prefix="xeno_visual_bench_"))
    try:
        all_wl_rows: Dict[str, List[Dict[str, Any]]] = {}
        capture_stats: Dict[str, Any] = {}
        lazarus_stats: List[Dict[str, Any]] = []
        board_summaries: List[Dict[str, Any]] = []
        all_frames_for_xvm: List[Tuple[str, bytes, int, int, bool]] = []
        raw_tape_parts: List[bytes] = []
        xsv1_parts: List[bytes] = []
        total_raw = 0
        total_frames = 0

        for wl in WORKLOADS:
            stem = wl["stem"]
            url = f"{base_url}/{wl['path']}"
            print(f"[capture] {stem} <- {url}")
            captured, cstat = capture_ui_sequence(url, wl["actions"], viewport=(vw, vh))
            labels = [lbl for lbl, _ in captured]
            frames = [rgb for _, rgb in captured]
            capture_stats[stem] = cstat
            total_frames += len(frames)
            total_raw += len(frames) * vw * vh * 3

            for i, (lbl, rgb) in enumerate(captured):
                all_frames_for_xvm.append((f"{stem}:{lbl}", rgb, vw, vh, i == 0))
                raw_tape_parts.append(rgb)

            print(f"[bench]   {stem} ({len(frames)} frames, {len(frames)*vw*vh*3/1048576:.2f} MiB raw)")
            rows, xsv1_blob, xsv1_meta, laz = benchmark_workload(native, stem, frames, vw, vh)
            all_wl_rows[stem] = rows
            lazarus_stats.append(laz)
            xsv1_parts.append(xsv1_blob)

            xsv1_path = out_dir / f"{stem}.xsv1"
            xsv1_path.write_bytes(xsv1_blob)
            prev = materialize_preview(
                frames, vw, vh, out_dir, stem,
                labels=labels, fps=1.5, gif_width=800, sheet_max_tiles=6,
            )
            board_summaries.append(format_board_summary(stem, xsv1_meta, prev, xsv1_path))

        agg = aggregate_rows(all_wl_rows, total_raw, total_frames)
        print("[xvm-v5]  Sweeping bounded hot RAM caps (2 / 4 / 8 MiB)...")
        xvm_v5 = benchmark_xvm_v5(native, all_frames_for_xvm)

        print("[xvm-v3]  Building libxenofs.so + xenofs_pack and testing LD_PRELOAD lazy VFS...")
        raw_tape = b"".join(raw_tape_parts)
        xsv1_all = b"".join(xsv1_parts)
        xvm_v3 = benchmark_xvm_v3(raw_tape, xsv1_all, tmp_dir)

        report = {
            "timestamp_utc": time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime()),
            "viewport": [vw, vh],
            "total_frames": total_frames,
            "total_raw_bytes": total_raw,
            "total_raw_mib": round(total_raw / 1048576.0, 2),
            "capture_stats": capture_stats,
            "board_summaries": board_summaries,
            "aggregate_9codecs": agg,
            "per_workload": all_wl_rows,
            "lazarus_xvl1": lazarus_stats,
            "xvm_v5_sweep": xvm_v5,
            "xvm_v3_lazy_vfs": xvm_v3,
        }
        out_json = out_dir / "benchmark_metrics.json"
        out_json.write_text(json.dumps(report, indent=2), encoding="utf-8")
        print(f"[done]    Saved metrics to {out_json}")
        return 0
    finally:
        srv.shutdown()
        shutil.rmtree(tmp_dir, ignore_errors=True)


if __name__ == "__main__":
    raise SystemExit(main())
