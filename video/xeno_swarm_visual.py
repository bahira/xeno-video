#!/usr/bin/env python3
"""XENO Visual Swarm Context Protocol (`.xv` + `XVL1` Lazarus + `XVM v5`/`v3`).

Pure Python stdlib + ctypes + Pillow (zero NumPy / OpenCV required).

Provides:
- `XenoVideoNative`: compiles (strictly outside the repo) and wraps
  `video/xeno_video.c` (Mode 3 SubGreen + MED 2D + 8-way tANS, P-delta, skip)
  plus a small C99 helper wrapping `video/xeno_video_lazarus.h` (`XVL1` CRC32C
  GF(2) self-healing), adaptive Type-4 MED plane encoding, and exact RGB24
  diff/PSNR statistics.
- `pack_xsv1` / `unpack_xsv1`: canonical lossless swarm visual bundle (`XSV1`)
  wrapping per-frame `.xv` payloads in `XVL1` CRC32C-sealed tiles with final
  RGB24 SHA-256 verification and `xvl_heal_at()` 1..4-byte GF(2) recovery.
- `XVMSwarmVisualArena`: bounded-RAM multi-agent visual history arena inspired
  by `XVM v5` (`xeno-lang` XL aging-utility eviction protecting pinned
  keyframes + cold compressed slabs + SHA-256 verified restore).
- `materialize_preview`: generates compact PNG keyframe, contact-sheet PNG, and
  animated GIF previews on demand for peer swarm agents / VLMs.
- `capture_ui_sequence`: captures real multi-frame browser UI sequences via
  Playwright + headless Google Chrome.
"""
from __future__ import annotations

import ctypes
import hashlib
import json
import math
import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import threading
import time
from typing import Any, Callable, Dict, Iterable, List, Optional, Sequence, Tuple
import zlib

from PIL import Image, ImageDraw

REPO_ROOT = Path(__file__).resolve().parent.parent
VIDEO_DIR = Path(__file__).resolve().parent
BAHIRA_ROOT = REPO_ROOT.parent
DEFAULT_XENO_TESTS_DIR = BAHIRA_ROOT / "xeno" / "tests"
DEFAULT_XENO_LANG_DIR = BAHIRA_ROOT / "xeno-lang"
DEFAULT_CACHE_DIR = Path(tempfile.gettempdir()) / "xeno_visual_cache"

XSV1_MAGIC = b"XSV1"
XSV1_VERSION = 1
XSV1_FLAG_ADAPTIVE = 1
# Header: magic(4), version(u16), flags(u16), w(u32), h(u32), fps_ms(u32), n_frames(u32), raw_sha256(32)
XSV1_HDR = struct.Struct("<4sHHIIII32s")
# Per-frame tile header matching xvl_header_t: magic(u32), tile_len(u32), crc32c(u32)
XVL_HDR = struct.Struct("<III")
XVL_MAGIC = 0x314C5658

FRAME_TYPE_NAMES = {
    0: "I", 1: "P", 2: "raw", 3: "skip", 4: "P4",
    5: "I-LZ", 6: "P-LZ", 7: "I-LZT", 8: "P-LZT", 9: "P-SCRL",
}
XL_ARENA_SLOTS = 16

_HELPER_C_SOURCE = r'''
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include "xeno_video_lazarus.h"

void xsv_seal_tile_c(const uint8_t *tile, uint32_t len, uint32_t *hdr_out3) {
    xvl_header_t h;
    xvl_seal_tile(tile, len, &h);
    hdr_out3[0] = h.magic;
    hdr_out3[1] = h.tile_len;
    hdr_out3[2] = h.crc32c;
}

int xsv_verify_tile_c(const uint8_t *tile, const uint32_t *hdr3) {
    xvl_header_t h;
    h.magic = hdr3[0];
    h.tile_len = hdr3[1];
    h.crc32c = hdr3[2];
    return xvl_verify_tile(tile, &h);
}

int xsv_heal_at_c(uint8_t *tile, const uint32_t *hdr3, const size_t *offsets, size_t k) {
    xvl_header_t h;
    h.magic = hdr3[0];
    h.tile_len = hdr3[1];
    h.crc32c = hdr3[2];
    return xvl_heal_at(tile, &h, offsets, k);
}

/* Blind recovery for a single corrupted byte at an unknown offset in tile. */
int xsv_heal_1byte_blind_c(uint8_t *tile, const uint32_t *hdr3, size_t *offset_out) {
    xvl_header_t h;
    h.magic = hdr3[0];
    h.tile_len = hdr3[1];
    h.crc32c = hdr3[2];
    if (!tile || h.magic != XVL_MAGIC || h.tile_len == 0) return -1;
    uint32_t target = xvl_crc32c(tile, h.tile_len) ^ h.crc32c;
    if (target == 0) return 0;

    uint32_t basis[8];
    for (int b = 0; b < 8; b++) {
        basis[b] = xvl_crc_delta_byte((uint8_t)(1u << b));
    }
    /* Precompute O(1) open-addressed syndrome -> byte-diff hash table (512 slots for 255 entries). */
    uint32_t syn_keys[512];
    uint8_t syn_vals[512];
    memset(syn_keys, 0, sizeof(syn_keys));
    memset(syn_vals, 0, sizeof(syn_vals));
    for (uint32_t d = 1u; d <= 255u; d++) {
        uint32_t syn = 0;
        for (int b = 0; b < 8; b++) if ((d >> b) & 1u) syn ^= basis[b];
        uint32_t slot = (syn * 2654435761u) >> 23;
        while (syn_vals[slot] != 0) slot = (slot + 1u) & 511u;
        syn_keys[slot] = syn;
        syn_vals[slot] = (uint8_t)d;
    }

    /* Compute inverse 1-byte step matrix to walk backward from the end. */
    uint32_t step[32], inv[32];
    xvl_gf2_mat_zero_step(step);
    /* Build inverse via Gauss-Jordan over GF(2). */
    uint32_t aug_l[32], aug_r[32];
    for (int i = 0; i < 32; i++) { aug_l[i] = step[i]; aug_r[i] = (1u << i); }
    for (int col = 0; col < 32; col++) {
        int piv = -1;
        for (int r = col; r < 32; r++) {
            if ((aug_l[r] >> col) & 1u) { piv = r; break; }
        }
        if (piv < 0) return -1;
        if (piv != col) {
            uint32_t tl = aug_l[col]; aug_l[col] = aug_l[piv]; aug_l[piv] = tl;
            uint32_t tr = aug_r[col]; aug_r[col] = aug_r[piv]; aug_r[piv] = tr;
        }
        for (int r = 0; r < 32; r++) {
            if (r != col && ((aug_l[r] >> col) & 1u)) {
                aug_l[r] ^= aug_l[col];
                aug_r[r] ^= aug_r[col];
            }
        }
    }
    for (int i = 0; i < 32; i++) inv[i] = 0;
    for (int r = 0; r < 32; r++) {
        for (int c = 0; c < 32; c++) {
            if ((aug_r[r] >> c) & 1u) inv[c] |= (1u << r);
        }
    }
    if (xvl_gf2_mul_vec(step, inv[0]) != 1u) {
        memcpy(inv, aug_r, sizeof(inv));
    }

    uint32_t cur = target;
    for (size_t back = 0; back < h.tile_len; back++) {
        uint32_t slot = (cur * 2654435761u) >> 23;
        while (syn_vals[slot] != 0) {
            if (syn_keys[slot] == cur) {
                uint8_t d = syn_vals[slot];
                size_t off = h.tile_len - 1u - back;
                tile[off] ^= d;
                if (xvl_crc32c(tile, h.tile_len) == h.crc32c) {
                    if (offset_out) *offset_out = off;
                    return 0;
                }
                tile[off] ^= d;
            }
            slot = (slot + 1u) & 511u;
        }
        cur = xvl_gf2_mul_vec(inv, cur);
    }
    return -1;
}

void xsv_plane_residual_c(const uint8_t *cur, const uint8_t *prev, uint8_t *out, size_t n) {
    for (size_t i = 0; i < n; i++) {
        out[i] = (uint8_t)(((int)cur[i] - (int)prev[i] + 128) & 0xFF);
    }
}

void xsv_plane_reconstruct_c(const uint8_t *res, const uint8_t *prev, uint8_t *out, size_t n) {
    for (size_t i = 0; i < n; i++) {
        out[i] = (uint8_t)(((int)res[i] + (int)prev[i] - 128) & 0xFF);
    }
}

void xsv_rgb_diff_stats_c(
    const uint8_t *a,
    const uint8_t *b,
    size_t n_pixels,
    uint64_t *sse_out,
    uint32_t *max_abs_out,
    uint64_t *changed_pix_out
) {
    uint64_t sse = 0;
    uint32_t max_abs = 0;
    uint64_t changed = 0;
    for (size_t i = 0; i < n_pixels; i++) {
        size_t o = i * 3u;
        int dr = (int)a[o] - (int)b[o];
        int dg = (int)a[o + 1u] - (int)b[o + 1u];
        int db = (int)a[o + 2u] - (int)b[o + 2u];
        if (dr | dg | db) changed++;
        uint32_t ar = (uint32_t)(dr < 0 ? -dr : dr);
        uint32_t ag = (uint32_t)(dg < 0 ? -dg : dg);
        uint32_t ab = (uint32_t)(db < 0 ? -db : db);
        if (ar > max_abs) max_abs = ar;
        if (ag > max_abs) max_abs = ag;
        if (ab > max_abs) max_abs = ab;
        sse += (uint64_t)(dr * dr + dg * dg + db * db);
    }
    *sse_out = sse;
    *max_abs_out = max_abs;
    *changed_pix_out = changed;
}
'''


def _ensure_outside_repo(path: Path) -> Path:
    resolved = path.resolve()
    repo_res = REPO_ROOT.resolve()
    if resolved == repo_res or repo_res in resolved.parents:
        raise ValueError(f"Build directory must be strictly outside repository: {resolved}")
    resolved.mkdir(parents=True, exist_ok=True)
    return resolved


def _compile_native_libs(
    cache_dir: Optional[Path] = None,
    xeno_tests_dir: Optional[Path] = None,
) -> Tuple[Path, Path]:
    out_dir = _ensure_outside_repo(cache_dir or DEFAULT_CACHE_DIR)
    if xeno_tests_dir:
        xeno_inc = Path(xeno_tests_dir)
    elif (VIDEO_DIR / "xeno_full_suite.c").is_file():
        xeno_inc = VIDEO_DIR
    else:
        xeno_inc = DEFAULT_XENO_TESTS_DIR
    xv_src = VIDEO_DIR / "xeno_video.c"
    xt11_hdr = VIDEO_DIR / "xeno_tans11.h"
    xvl_hdr = VIDEO_DIR / "xeno_video_lazarus.h"

    xv_so = out_dir / "libxeno_video.so"
    helper_c = out_dir / "xsv_lazarus_helper.c"
    helper_so = out_dir / "libxsv_lazarus_helper.so"

    xv_deps = [xv_src]
    if xt11_hdr.is_file():
        xv_deps.append(xt11_hdr)
    if (xeno_inc / "xeno_full_suite.c").is_file():
        xv_deps.append(xeno_inc / "xeno_full_suite.c")
    xv_latest_mtime = max(p.stat().st_mtime for p in xv_deps)

    if not xv_so.exists() or xv_so.stat().st_mtime < xv_latest_mtime:
        if not (xeno_inc / "xeno_full_suite.c").is_file():
            raise FileNotFoundError(
                f"Missing xeno_full_suite.c in {xeno_inc}; pass xeno_tests_dir explicitly."
            )
        cmd = [
            "gcc", "-std=gnu99", "-O3", "-mavx2", "-mbmi2", "-mfma", "-shared", "-fPIC",
            str(xv_src), "-I", str(VIDEO_DIR), "-I", str(xeno_inc), "-o", str(xv_so), "-lm",
        ]
        subprocess.run(cmd, check=True)

    helper_stale = (
        not helper_so.exists()
        or not helper_c.exists()
        or helper_c.read_text(encoding="utf-8") != _HELPER_C_SOURCE
        or helper_so.stat().st_mtime < xvl_hdr.stat().st_mtime
    )
    if helper_stale:
        helper_c.write_text(_HELPER_C_SOURCE, encoding="utf-8")
        cmd = [
            "gcc", "-O3", "-Wall", "-Wextra", "-Werror", "-std=c99",
            "-shared", "-fPIC", str(helper_c), "-I", str(VIDEO_DIR),
            "-o", str(helper_so),
        ]
        subprocess.run(cmd, check=True)

    return xv_so, helper_so


class XenoVideoNative:
    """Thread-safe ctypes wrapper around `xeno_video.c` and `xeno_video_lazarus.h`."""

    def __init__(
        self,
        cache_dir: Optional[Path] = None,
        xeno_tests_dir: Optional[Path] = None,
    ) -> None:
        self.xv_so, self.helper_so = _compile_native_libs(cache_dir, xeno_tests_dir)
        self._lock = threading.Lock()
        u8p = ctypes.POINTER(ctypes.c_ubyte)
        u32p = ctypes.POINTER(ctypes.c_uint32)
        u64p = ctypes.POINTER(ctypes.c_uint64)
        szp = ctypes.POINTER(ctypes.c_size_t)

        self._xv = ctypes.CDLL(str(self.xv_so))
        self._xv.xv_max_frame.argtypes = [ctypes.c_int, ctypes.c_int]
        self._xv.xv_max_frame.restype = ctypes.c_int
        self._xv.xv_encode_frame.argtypes = [
            u8p, ctypes.c_int, ctypes.c_int, u8p, u8p, ctypes.c_int,
        ]
        self._xv.xv_encode_frame.restype = ctypes.c_int
        self._xv.xv_decode_frame.argtypes = [
            u8p, ctypes.c_int, ctypes.c_int, ctypes.c_int, u8p, u8p,
        ]
        self._xv.xv_decode_frame.restype = ctypes.c_int
        self._xv.xv_compress_plane.argtypes = [
            u8p, ctypes.c_int, ctypes.c_int, u8p, ctypes.c_int,
        ]
        self._xv.xv_compress_plane.restype = ctypes.c_int
        self._xv.xv_decompress_plane.argtypes = [
            u8p, ctypes.c_int, ctypes.c_int, ctypes.c_int, u8p,
        ]
        self._xv.xv_decompress_plane.restype = ctypes.c_int
        self._xv.xv_ctx_create.argtypes = []
        self._xv.xv_ctx_create.restype = ctypes.c_void_p
        self._xv.xv_ctx_destroy.argtypes = [ctypes.c_void_p]
        self._xv.xv_ctx_destroy.restype = None
        self._xv.xv_encode_frame_v2_ctx.argtypes = [
            ctypes.c_void_p, u8p, ctypes.c_int, ctypes.c_int, u8p, u8p, ctypes.c_int,
        ]
        self._xv.xv_encode_frame_v2_ctx.restype = ctypes.c_int
        self._xv.xv_decode_frame_ctx.argtypes = [
            ctypes.c_void_p, u8p, ctypes.c_int, ctypes.c_int, ctypes.c_int, u8p, u8p,
        ]
        self._xv.xv_decode_frame_ctx.restype = ctypes.c_int
        self._ctx_v2 = self._xv.xv_ctx_create()
        if not self._ctx_v2:
            raise MemoryError("xv_ctx_create() returned NULL")

        self._hlp = ctypes.CDLL(str(self.helper_so))
        self._hlp.xsv_seal_tile_c.argtypes = [u8p, ctypes.c_uint32, u32p]
        self._hlp.xsv_seal_tile_c.restype = None
        self._hlp.xsv_verify_tile_c.argtypes = [u8p, u32p]
        self._hlp.xsv_verify_tile_c.restype = ctypes.c_int
        self._hlp.xsv_heal_at_c.argtypes = [u8p, u32p, szp, ctypes.c_size_t]
        self._hlp.xsv_heal_at_c.restype = ctypes.c_int
        self._hlp.xsv_heal_1byte_blind_c.argtypes = [u8p, u32p, szp]
        self._hlp.xsv_heal_1byte_blind_c.restype = ctypes.c_int
        self._hlp.xsv_plane_residual_c.argtypes = [u8p, u8p, u8p, ctypes.c_size_t]
        self._hlp.xsv_plane_residual_c.restype = None
        self._hlp.xsv_plane_reconstruct_c.argtypes = [u8p, u8p, u8p, ctypes.c_size_t]
        self._hlp.xsv_plane_reconstruct_c.restype = None
        self._hlp.xsv_rgb_diff_stats_c.argtypes = [
            u8p, u8p, ctypes.c_size_t, u64p, u32p, u64p,
        ]
        self._hlp.xsv_rgb_diff_stats_c.restype = None

    @staticmethod
    def _u8p(buf: Any) -> ctypes.POINTER(ctypes.c_ubyte):
        return ctypes.cast(buf, ctypes.POINTER(ctypes.c_ubyte))

    def encode_frame(
        self,
        rgb: bytes,
        w: int,
        h: int,
        prev: Optional[bytes] = None,
        *,
        adaptive_plane: bool = False,
        v2: bool = False,
    ) -> bytes:
        raw_len = w * h * 3
        if len(rgb) != raw_len:
            raise ValueError(f"Expected {raw_len} RGB24 bytes, got {len(rgb)}")
        if prev is not None and len(prev) != raw_len:
            raise ValueError(f"Expected {raw_len} prev RGB24 bytes, got {len(prev)}")

        cur_buf = ctypes.create_string_buffer(rgb, raw_len)
        prev_buf = ctypes.create_string_buffer(prev, raw_len) if prev is not None else None
        cap = int(self._xv.xv_max_frame(w, h))
        out_buf = ctypes.create_string_buffer(cap)

        with self._lock:
            if v2:
                n = int(
                    self._xv.xv_encode_frame_v2_ctx(
                        self._ctx_v2,
                        self._u8p(cur_buf), w, h,
                        self._u8p(prev_buf) if prev_buf is not None else None,
                        self._u8p(out_buf), cap,
                    )
                )
            else:
                n = int(
                    self._xv.xv_encode_frame(
                        self._u8p(cur_buf), w, h,
                        self._u8p(prev_buf) if prev_buf is not None else None,
                        self._u8p(out_buf), cap,
                    )
                )
            if n < 0:
                raise RuntimeError(f"xv_encode_frame failed ({n})")
            best = out_buf.raw[:n]

            if adaptive_plane and prev_buf is not None and best[0] != 3:
                res_buf = ctypes.create_string_buffer(raw_len)
                self._hlp.xsv_plane_residual_c(
                    self._u8p(cur_buf), self._u8p(prev_buf), self._u8p(res_buf), raw_len,
                )
                p_out = ctypes.create_string_buffer(cap)
                pn = int(self._xv.xv_compress_plane(self._u8p(res_buf), w, h, self._u8p(p_out), cap))
                if pn > 0 and (5 + pn) < len(best):
                    best = struct.pack("<BI", 4, pn) + p_out.raw[:pn]

        return best

    def decode_frame(
        self,
        payload: bytes,
        w: int,
        h: int,
        prev: Optional[bytes] = None,
    ) -> bytes:
        if len(payload) < 5:
            raise ValueError(f"Truncated .xv frame payload: {len(payload)} bytes")
        raw_len = w * h * 3
        ftype = payload[0]
        prev_buf = ctypes.create_string_buffer(prev, raw_len) if prev is not None else None
        out_buf = ctypes.create_string_buffer(raw_len)

        with self._lock:
            if ftype == 4:
                if prev_buf is None:
                    raise ValueError("Type-4 P-plane frame requires previous reference frame")
                plen = struct.unpack_from("<I", payload, 1)[0]
                if 5 + plen != len(payload):
                    raise ValueError(f"Type-4 length mismatch: {5 + plen} != {len(payload)}")
                p_in = ctypes.create_string_buffer(payload[5:], plen)
                res_buf = ctypes.create_string_buffer(raw_len)
                rc = int(self._xv.xv_decompress_plane(self._u8p(p_in), plen, w, h, self._u8p(res_buf)))
                if rc != raw_len:
                    raise ValueError(f"xv_decompress_plane failed (got {rc}, expected {raw_len})")
                self._hlp.xsv_plane_reconstruct_c(
                    self._u8p(res_buf), self._u8p(prev_buf), self._u8p(out_buf), raw_len,
                )
            else:
                in_buf = ctypes.create_string_buffer(payload, len(payload))
                rc = int(
                    self._xv.xv_decode_frame_ctx(
                        self._ctx_v2,
                        self._u8p(in_buf), len(payload), w, h,
                        self._u8p(prev_buf) if prev_buf is not None else None,
                        self._u8p(out_buf),
                    )
                )
                if rc != 0:
                    raise ValueError(f"xv_decode_frame_ctx failed ({rc}) for frame type {ftype}")

        return out_buf.raw

    def seal_tile(self, tile: bytes) -> Tuple[int, int, int]:
        hdr = (ctypes.c_uint32 * 3)()
        buf = ctypes.create_string_buffer(tile, len(tile))
        self._hlp.xsv_seal_tile_c(self._u8p(buf), len(tile), hdr)
        return int(hdr[0]), int(hdr[1]), int(hdr[2])

    def verify_tile(self, tile: bytes, hdr: Tuple[int, int, int]) -> bool:
        hdr_arr = (ctypes.c_uint32 * 3)(*hdr)
        buf = ctypes.create_string_buffer(tile, len(tile))
        return int(self._hlp.xsv_verify_tile_c(self._u8p(buf), hdr_arr)) == 0

    def heal_at(
        self,
        tile: bytes,
        hdr: Tuple[int, int, int],
        offsets: Sequence[int],
    ) -> Tuple[bool, bytes]:
        k = len(offsets)
        if k == 0 or k > 4:
            return False, tile
        hdr_arr = (ctypes.c_uint32 * 3)(*hdr)
        off_arr = (ctypes.c_size_t * k)(*[int(o) for o in offsets])
        buf = ctypes.create_string_buffer(tile, len(tile))
        rc = int(self._hlp.xsv_heal_at_c(self._u8p(buf), hdr_arr, off_arr, k))
        return rc == 0, buf.raw

    def heal_1byte_blind(
        self,
        tile: bytes,
        hdr: Tuple[int, int, int],
    ) -> Tuple[bool, bytes, int]:
        hdr_arr = (ctypes.c_uint32 * 3)(*hdr)
        buf = ctypes.create_string_buffer(tile, len(tile))
        off_out = ctypes.c_size_t(0)
        rc = int(self._hlp.xsv_heal_1byte_blind_c(self._u8p(buf), hdr_arr, ctypes.byref(off_out)))
        return rc == 0, buf.raw, int(off_out.value)

    def rgb_diff_stats(self, a: bytes, b: bytes, w: int, h: int) -> Dict[str, Any]:
        n_pix = w * h
        expected = n_pix * 3
        if len(a) != expected or len(b) != expected:
            raise ValueError(f"rgb_diff_stats size mismatch: {len(a)} vs {len(b)} vs {expected}")
        ba = ctypes.create_string_buffer(a, expected)
        bb = ctypes.create_string_buffer(b, expected)
        sse = ctypes.c_uint64(0)
        max_abs = ctypes.c_uint32(0)
        changed = ctypes.c_uint64(0)
        self._hlp.xsv_rgb_diff_stats_c(
            self._u8p(ba), self._u8p(bb), n_pix,
            ctypes.byref(sse), ctypes.byref(max_abs), ctypes.byref(changed),
        )
        sse_v = int(sse.value)
        if sse_v == 0:
            psnr_db = math.inf
            bit_exact = True
        else:
            mse = sse_v / float(expected)
            psnr_db = 10.0 * math.log10((255.0 * 255.0) / mse)
            bit_exact = False
        return {
            "bit_exact": bit_exact,
            "sse": sse_v,
            "max_abs_err": int(max_abs.value),
            "changed_pixels": int(changed.value),
            "changed_pct": 100.0 * float(changed.value) / float(max(1, n_pix)),
            "psnr_db": psnr_db,
        }


def pack_xsv1(
    frames: Sequence[bytes],
    w: int,
    h: int,
    *,
    fps_ms: int = 500,
    keyint: int = 30,
    adaptive_plane: bool = True,
    codec_mode: str = "v1",
    native: Optional[XenoVideoNative] = None,
) -> Tuple[bytes, Dict[str, Any]]:
    """Encode RGB24 frames into an `XSV1` container (`.xv` + `XVL1` CRC32C tiles)."""
    if not frames:
        raise ValueError("pack_xsv1 requires at least one frame")
    use_v2 = codec_mode == "v2"
    eng = native or XenoVideoNative()
    raw_hash = hashlib.sha256()
    records: List[bytes] = []
    type_counts: Dict[str, int] = {}
    prev: Optional[bytes] = None
    t0 = time.perf_counter()

    for idx, rgb in enumerate(frames):
        raw_hash.update(rgb)
        ref = None if (keyint > 0 and idx % keyint == 0) else prev
        payload = eng.encode_frame(rgb, w, h, ref, adaptive_plane=adaptive_plane, v2=use_v2)
        hdr = eng.seal_tile(payload)
        tname = FRAME_TYPE_NAMES.get(payload[0], str(payload[0]))
        type_counts[tname] = type_counts.get(tname, 0) + 1
        records.append(XVL_HDR.pack(*hdr) + payload)
        prev = rgb

    enc_s = time.perf_counter() - t0
    flags = (XSV1_FLAG_ADAPTIVE if adaptive_plane else 0) | (2 if use_v2 else 0)
    digest = raw_hash.digest()
    blob = XSV1_HDR.pack(XSV1_MAGIC, XSV1_VERSION, flags, w, h, fps_ms, len(frames), digest) + b"".join(records)
    raw_bytes = len(frames) * w * h * 3
    meta = {
        "w": w,
        "h": h,
        "n_frames": len(frames),
        "raw_bytes": raw_bytes,
        "xsv1_bytes": len(blob),
        "ratio": len(blob) / float(raw_bytes),
        "pct_raw": 100.0 * len(blob) / float(raw_bytes),
        "encode_ms": enc_s * 1000.0,
        "type_counts": type_counts,
        "raw_sha256": digest.hex(),
        "xsv1_sha256": hashlib.sha256(blob).hexdigest(),
        "adaptive_plane": adaptive_plane,
        "codec_mode": codec_mode,
    }
    return blob, meta


def unpack_xsv1(
    data: bytes,
    *,
    native: Optional[XenoVideoNative] = None,
    allow_lazarus_heal: bool = True,
    known_fault_offsets: Optional[Dict[int, Sequence[int]]] = None,
) -> Tuple[List[bytes], Dict[str, Any]]:
    """Decode & verify an `XSV1` container with optional `XVL1` GF(2) self-healing."""
    if len(data) < XSV1_HDR.size:
        raise ValueError("Truncated XSV1 header")
    magic, version, flags, w, h, fps_ms, n_frames, expected_raw_sha = XSV1_HDR.unpack_from(data, 0)
    if magic != XSV1_MAGIC or version != XSV1_VERSION:
        raise ValueError(f"Invalid XSV1 header: magic={magic!r}, version={version}")
    eng = native or XenoVideoNative()
    pos = XSV1_HDR.size
    frames: List[bytes] = []
    raw_hash = hashlib.sha256()
    prev: Optional[bytes] = None
    healed_frames = 0
    heal_ms = 0.0
    t0 = time.perf_counter()

    for idx in range(n_frames):
        if pos + XVL_HDR.size > len(data):
            raise ValueError(f"Truncated XVL1 header at frame {idx}")
        hdr = XVL_HDR.unpack_from(data, pos)
        pos += XVL_HDR.size
        tile_magic, tile_len, _crc = hdr
        if tile_magic != XVL_MAGIC or pos + tile_len > len(data):
            raise ValueError(f"Corrupt XVL1 tile framing at frame {idx}")
        payload = data[pos : pos + tile_len]
        pos += tile_len

        if not eng.verify_tile(payload, hdr):
            if not allow_lazarus_heal:
                raise ValueError(f"XVL1 CRC32C mismatch at frame {idx} (healing disabled)")
            th0 = time.perf_counter()
            ok = False
            if known_fault_offsets and idx in known_fault_offsets:
                ok, payload = eng.heal_at(payload, hdr, known_fault_offsets[idx])
            else:
                ok, payload, _off = eng.heal_1byte_blind(payload, hdr)
            heal_ms += (time.perf_counter() - th0) * 1000.0
            if not ok:
                raise ValueError(f"Unrecoverable XVL1 CRC32C corruption at frame {idx}")
            healed_frames += 1

        ref = prev if payload[0] in (1, 3, 4, 6, 8, 9) else None
        rgb = eng.decode_frame(payload, w, h, ref)
        raw_hash.update(rgb)
        frames.append(rgb)
        prev = rgb

    if pos != len(data):
        raise ValueError(f"Trailing bytes in XSV1 container: {len(data) - pos}")
    actual_sha = raw_hash.digest()
    if actual_sha != expected_raw_sha:
        raise ValueError(
            f"XSV1 raw SHA-256 mismatch: expected {expected_raw_sha.hex()[:12]}, got {actual_sha.hex()[:12]}"
        )
    dec_s = time.perf_counter() - t0
    return frames, {
        "w": w,
        "h": h,
        "fps_ms": fps_ms,
        "flags": flags,
        "n_frames": n_frames,
        "decode_ms": dec_s * 1000.0,
        "healed_frames": healed_frames,
        "heal_ms": heal_ms,
        "raw_sha256": actual_sha.hex(),
        "bit_exact": True,
    }


def _try_load_xl_evict_fn() -> Tuple[Optional[Callable[..., int]], str]:
    """Load `xl_persistent_xvm_arena_evict_i32` from `bahira/xeno-lang` if available."""
    tools_dir = DEFAULT_XENO_LANG_DIR / "tools"
    if not (tools_dir / "persistent_runner.py").is_file():
        return None, "python-fallback"
    try:
        if str(DEFAULT_XENO_LANG_DIR) not in sys.path:
            sys.path.insert(0, str(DEFAULT_XENO_LANG_DIR))
        from tools.persistent_runner import compile_persistent_engine  # type: ignore

        res = compile_persistent_engine()
        lib = res[0] if isinstance(res, tuple) else ctypes.CDLL(str(res))
        fn = lib.xl_persistent_xvm_arena_evict_i32
        fn.argtypes = [
            ctypes.POINTER(ctypes.c_float),
            ctypes.POINTER(ctypes.c_float),
            ctypes.POINTER(ctypes.c_int32),
            ctypes.c_int32,
            ctypes.c_float,
        ]
        fn.restype = ctypes.c_int32
        return fn, "xl-c99"
    except Exception:
        return None, "python-fallback"


class _VisualSlot:
    __slots__ = ("slot_id", "label", "raw_bytes", "created_t", "utility", "pinned", "sha256", "hot_data")

    def __init__(
        self,
        slot_id: int,
        label: str,
        raw_bytes: int,
        created_t: float,
        utility: float,
        pinned: bool,
        sha256: str,
        hot_data: bytes,
    ) -> None:
        self.slot_id = slot_id
        self.label = label
        self.raw_bytes = raw_bytes
        self.created_t = created_t
        self.utility = utility
        self.pinned = pinned
        self.sha256 = sha256
        self.hot_data = hot_data


class XVMSwarmVisualArena:
    """Bounded-RAM `XVM v5` visual frame arena for multi-agent swarm history.

    - Keyframes (`pinned=True`) are immune to eviction (`pinned_evictions == 0`).
    - Cold slabs store `.xv` (plus optional `zlib`) compressed payloads with
      SHA-256 verification on restore (1-bit tamper raises `ValueError`).
    - Uses `xeno-lang`'s compiled XL `xl_persistent_xvm_arena_evict_i32` whenever
      `len(hot) <= 16`, with exact aging-utility Python parity otherwise.
    """

    def __init__(
        self,
        max_hot_bytes: int,
        *,
        decay: float = 0.05,
        zlib_level: int = 6,
        use_zlib: bool = True,
        native: Optional[XenoVideoNative] = None,
    ) -> None:
        if max_hot_bytes < 1:
            raise ValueError("max_hot_bytes must be >= 1")
        self.max_hot_bytes = int(max_hot_bytes)
        self.decay = float(decay)
        self.zlib_level = int(zlib_level)
        self.use_zlib = bool(use_zlib)
        self.native = native or XenoVideoNative()
        self._xl_evict, self.evict_backend = _try_load_xl_evict_fn()

        self.hot: List[_VisualSlot] = []
        # slot_id -> (compressed_xv_bytes, expected_raw_sha256, w, h, ref_slot_id, is_zlib, raw_len)
        self._cold: Dict[int, Tuple[bytes, str, int, int, Optional[int], bool, int]] = {}
        self.hot_bytes = 0
        self.peak_hot_bytes = 0
        self.cold_bytes = 0
        self.raw_bytes_total = 0
        self.evictions = 0
        self.pinned_evictions = 0
        self.restores = 0
        self.restore_latencies_ms: List[float] = []
        self._next_id = 0
        self._clock = 0.0

    def _pick_victim(self, now_t: float) -> int:
        if not self.hot:
            return -1
        if self._xl_evict is not None and len(self.hot) <= XL_ARENA_SLOTS:
            n = len(self.hot)
            ages = [max(0.0, float(now_t - s.created_t)) for s in self.hot] + [0.0] * (XL_ARENA_SLOTS - n)
            utils = [float(s.utility) for s in self.hot] + [0.0] * (XL_ARENA_SLOTS - n)
            pins = [1 if s.pinned else 0 for s in self.hot] + [1] * (XL_ARENA_SLOTS - n)
            idx = int(
                self._xl_evict(
                    (ctypes.c_float * XL_ARENA_SLOTS)(*ages),
                    (ctypes.c_float * XL_ARENA_SLOTS)(*utils),
                    (ctypes.c_int32 * XL_ARENA_SLOTS)(*pins),
                    n,
                    float(self.decay),
                )
            )
            if 0 <= idx < n and not self.hot[idx].pinned:
                return idx
            return -1

        best_idx = -1
        best_score = float("inf")
        for i, s in enumerate(self.hot):
            if s.pinned:
                continue
            age = max(0.0, now_t - s.created_t)
            score = s.utility / (1.0 + self.decay * age)
            if score < best_score:
                best_score = score
                best_idx = i
        return best_idx

    def _evict_for(self, incoming_bytes: int, now_t: float) -> None:
        while self.hot and (self.hot_bytes + incoming_bytes > self.max_hot_bytes):
            v = self._pick_victim(now_t)
            if v < 0:
                break
            removed = self.hot.pop(v)
            if removed.pinned:
                self.pinned_evictions += 1
            self.hot_bytes -= removed.raw_bytes
            removed.hot_data = b""
            self.evictions += 1

    def put_frame(
        self,
        label: str,
        rgb: bytes,
        w: int,
        h: int,
        *,
        utility: float = 1.0,
        pinned: bool = False,
        adaptive_plane: bool = True,
    ) -> int:
        self._clock += 1.0
        raw_len = w * h * 3
        if len(rgb) != raw_len:
            raise ValueError(f"Expected {raw_len} RGB24 bytes, got {len(rgb)}")
        sha = hashlib.sha256(rgb).hexdigest()

        # Store every frame as an independent intra cold slab so arbitrary cold
        # random access is O(1) without decoding a long P-frame chain.
        xv_payload = self.native.encode_frame(rgb, w, h, None, adaptive_plane=adaptive_plane)
        if self.use_zlib:
            z_payload = zlib.compress(xv_payload, level=self.zlib_level)
            if len(z_payload) < len(xv_payload):
                cold_blob, is_zlib = z_payload, True
            else:
                cold_blob, is_zlib = xv_payload, False
        else:
            cold_blob, is_zlib = xv_payload, False

        self._next_id += 1
        sid = self._next_id
        self._cold[sid] = (cold_blob, sha, w, h, None, is_zlib, raw_len)
        self.cold_bytes += len(cold_blob)
        self.raw_bytes_total += raw_len

        self._evict_for(raw_len, self._clock)
        admit_hot = pinned or (self.hot_bytes + raw_len <= self.max_hot_bytes)
        if admit_hot:
            self.hot.append(_VisualSlot(sid, label, raw_len, self._clock, utility, pinned, sha, rgb))
            self.hot_bytes += raw_len
            if self.hot_bytes > self.peak_hot_bytes:
                self.peak_hot_bytes = self.hot_bytes
        else:
            self.evictions += 1
        return sid

    def restore_frame(self, slot_id: int) -> bytes:
        t0 = time.perf_counter()
        for s in self.hot:
            if s.slot_id == slot_id:
                actual = hashlib.sha256(s.hot_data).hexdigest()
                if actual != s.sha256:
                    raise ValueError(f"XVM visual hot checksum mismatch on slot {slot_id}")
                self.restores += 1
                self.restore_latencies_ms.append((time.perf_counter() - t0) * 1000.0)
                return s.hot_data

        if slot_id not in self._cold:
            raise KeyError(f"Unknown visual slot_id: {slot_id}")
        cold_blob, expected_sha, w, h, _ref, is_zlib, _raw_len = self._cold[slot_id]
        try:
            xv_payload = zlib.decompress(cold_blob) if is_zlib else cold_blob
        except zlib.error as exc:
            raise ValueError(f"XVM visual corrupt zlib cold slab on slot {slot_id}") from exc
        rgb = self.native.decode_frame(xv_payload, w, h, None)
        actual = hashlib.sha256(rgb).hexdigest()
        if actual != expected_sha:
            raise ValueError(
                f"XVM visual cold SHA-256 mismatch on slot {slot_id}: "
                f"expected {expected_sha[:12]}, got {actual[:12]}"
            )
        self.restores += 1
        self.restore_latencies_ms.append((time.perf_counter() - t0) * 1000.0)
        return rgb

    def tamper_cold_slab_for_test(self, slot_id: int, offset: int = 8) -> None:
        cold_blob, sha, w, h, ref, is_zlib, raw_len = self._cold[slot_id]
        b = bytearray(cold_blob)
        b[offset % len(b)] ^= 0x01
        self._cold[slot_id] = (bytes(b), sha, w, h, ref, is_zlib, raw_len)

    def stats(self) -> Dict[str, Any]:
        lats = sorted(self.restore_latencies_ms)
        def _pct(p: float) -> float:
            if not lats:
                return 0.0
            k = min(len(lats) - 1, max(0, int(round(p * (len(lats) - 1)))))
            return lats[k]
        return {
            "evict_backend": self.evict_backend,
            "max_hot_bytes": self.max_hot_bytes,
            "hot_slots": len(self.hot),
            "cold_slots": len(self._cold),
            "hot_bytes": self.hot_bytes,
            "peak_hot_bytes": self.peak_hot_bytes,
            "cold_bytes": self.cold_bytes,
            "raw_bytes_total": self.raw_bytes_total,
            "hot_reduction_x": self.raw_bytes_total / float(max(1, self.peak_hot_bytes)),
            "cold_ratio": self.cold_bytes / float(max(1, self.raw_bytes_total)),
            "total_footprint_ratio": (self.peak_hot_bytes + self.cold_bytes) / float(max(1, self.raw_bytes_total)),
            "evictions": self.evictions,
            "pinned_evictions": self.pinned_evictions,
            "restores": self.restores,
            "restore_p50_ms": _pct(0.50),
            "restore_p95_ms": _pct(0.95),
            "restore_max_ms": lats[-1] if lats else 0.0,
        }


def make_contact_sheet(
    images: Sequence[Image.Image],
    labels: Optional[Sequence[str]] = None,
    *,
    cols: int = 3,
    thumb_width: int = 420,
    max_tiles: int = 6,
) -> Image.Image:
    if not images:
        raise ValueError("make_contact_sheet requires at least one image")
    if len(images) > max_tiles:
        step = (len(images) - 1) / float(max_tiles - 1)
        idxs = [round(i * step) for i in range(max_tiles)]
    else:
        idxs = list(range(len(images)))

    selected = [images[i] for i in idxs]
    sel_labels = [labels[i] if labels and i < len(labels) else f"f{i}" for i in idxs]
    w0, h0 = selected[0].size
    th = max(1, int(round(thumb_width * (h0 / float(w0)))))
    cols = max(1, min(cols, len(selected)))
    rows = (len(selected) + cols - 1) // cols
    pad = 8
    header_h = 22
    canvas_w = pad + cols * (thumb_width + pad)
    canvas_h = pad + rows * (th + header_h + pad)
    sheet = Image.new("RGB", (canvas_w, canvas_h), (11, 15, 25))
    draw = ImageDraw.Draw(sheet)

    for k, (im, lbl) in enumerate(zip(selected, sel_labels)):
        r, c = divmod(k, cols)
        x = pad + c * (thumb_width + pad)
        y = pad + r * (th + header_h + pad)
        draw.rectangle([x, y, x + thumb_width, y + header_h + th], fill=(19, 27, 46), outline=(56, 189, 248))
        draw.text((x + 6, y + 4), lbl[:52], fill=(226, 232, 240))
        thumb = im.resize((thumb_width, th), Image.Resampling.LANCZOS)
        sheet.paste(thumb, (x, y + header_h))

    return sheet


def materialize_preview(
    frames: Sequence[bytes],
    w: int,
    h: int,
    out_dir: Path,
    stem: str,
    *,
    labels: Optional[Sequence[str]] = None,
    fps: float = 2.0,
    gif_width: int = 800,
    sheet_max_tiles: int = 6,
) -> Dict[str, Any]:
    """Emit keyframe PNG, contact-sheet PNG, and animated GIF previews."""
    out_path = Path(out_dir)
    out_path.mkdir(parents=True, exist_ok=True)
    imgs = [Image.frombytes("RGB", (w, h), f) for f in frames]

    kf_path = out_path / f"{stem}_keyframe.png"
    sheet_path = out_path / f"{stem}_sheet.png"
    gif_path = out_path / f"{stem}.gif"

    imgs[0].save(kf_path, format="PNG", compress_level=6)
    sheet = make_contact_sheet(imgs, labels, cols=3, thumb_width=420, max_tiles=sheet_max_tiles)
    sheet.save(sheet_path, format="PNG", compress_level=6)

    gh = max(1, int(round(gif_width * (h / float(w)))))
    gif_frames = [
        im.resize((gif_width, gh), Image.Resampling.LANCZOS).quantize(colors=256)
        for im in imgs
    ]
    duration_ms = max(100, int(round(1000.0 / max(0.25, fps))))
    gif_frames[0].save(
        gif_path,
        format="GIF",
        save_all=True,
        append_images=gif_frames[1:],
        duration=duration_ms,
        loop=0,
        optimize=True,
    )
    return {
        "keyframe_png": str(kf_path),
        "keyframe_bytes": kf_path.stat().st_size,
        "sheet_png": str(sheet_path),
        "sheet_bytes": sheet_path.stat().st_size,
        "gif": str(gif_path),
        "gif_bytes": gif_path.stat().st_size,
    }


def capture_ui_sequence(
    url: str,
    actions: Sequence[Dict[str, Any]],
    *,
    viewport: Tuple[int, int] = (1280, 720),
    executable_path: str = "/usr/bin/google-chrome",
) -> Tuple[List[Tuple[str, bytes]], Dict[str, Any]]:
    """Capture real RGB24 browser frames across scripted UI interactions."""
    from io import BytesIO
    from playwright.sync_api import sync_playwright

    vw, vh = viewport
    frames: List[Tuple[str, bytes]] = []
    errors: List[str] = []
    t0 = time.perf_counter()

    with sync_playwright() as p:
        browser = p.chromium.launch(
            executable_path=executable_path,
            headless=True,
            args=["--no-sandbox", "--disable-gpu", "--disable-dev-shm-usage"],
        )
        page = browser.new_page(viewport={"width": vw, "height": vh})
        page.on("pageerror", lambda exc: errors.append(str(exc)))
        page.goto(url, wait_until="domcontentloaded", timeout=30000)
        page.wait_for_timeout(600)

        for idx, act in enumerate(actions):
            label = str(act.get("label", f"step_{idx}"))
            try:
                if "click" in act:
                    loc = page.locator(act["click"]).first
                    if loc.count() > 0:
                        loc.click(timeout=5000)
                if "scroll_y" in act:
                    page.evaluate(f"window.scrollTo(0, {int(act['scroll_y'])})")
                if "eval" in act:
                    page.evaluate(str(act["eval"]))
                wait_ms = int(act.get("wait_ms", 220))
                if wait_ms > 0:
                    page.wait_for_timeout(wait_ms)
            except Exception as exc:
                errors.append(f"{label}: {exc}")
            png = page.screenshot(type="png")
            im = Image.open(BytesIO(png)).convert("RGB")
            if im.size != (vw, vh):
                im = im.resize((vw, vh), Image.Resampling.NEAREST)
            frames.append((label, im.tobytes()))

        browser.close()

    return frames, {
        "url": url,
        "viewport": [vw, vh],
        "n_frames": len(frames),
        "capture_ms": (time.perf_counter() - t0) * 1000.0,
        "errors": errors,
    }


def format_board_summary(
    stem: str,
    xsv1_meta: Dict[str, Any],
    preview_meta: Dict[str, Any],
    xsv1_path: Path,
) -> Dict[str, Any]:
    """Emit a compact `[visual]` swarm-board summary dict."""
    return {
        "tag": "[visual]",
        "stem": stem,
        "dims": f"{xsv1_meta['w']}x{xsv1_meta['h']}",
        "frames": xsv1_meta["n_frames"],
        "xsv1_path": str(xsv1_path),
        "xsv1_bytes": xsv1_meta["xsv1_bytes"],
        "raw_bytes": xsv1_meta["raw_bytes"],
        "ratio": round(xsv1_meta["ratio"], 4),
        "raw_sha256": xsv1_meta["raw_sha256"][:16],
        "psnr": "inf",
        "keyframe_png": preview_meta["keyframe_png"],
        "sheet_png": preview_meta["sheet_png"],
        "gif": preview_meta["gif"],
        "gif_bytes": preview_meta["gif_bytes"],
    }
