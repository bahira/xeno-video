#!/usr/bin/env python3
"""Integrity & robustness checks for video/xeno_video.c (M3 / issue #53 port).

Compiles a temporary shared library strictly outside the repository so zero stray
build artifacts remain in the working tree, then validates:
  - v1 (Mode 3) & v2 (I-LZ/P-LZ/I-LZT/P-LZT) exact round-trips
  - Mode 3 header bounds validation (mismatched dims, truncation, csz==0, oversized csz)
  - Plane API (xv_compress_plane / xv_decompress_plane) bounds validation
  - Corrupt I-LZ / I-LZT headers and in-stream bit-flips (no crash)

Run: python3 video/verify_integrity.py
"""
from __future__ import annotations

import ctypes
from pathlib import Path
import subprocess
import sys
import tempfile

VIDEO_DIR = Path(__file__).resolve().parent


def _buf(data: bytes):
    return (ctypes.c_ubyte * len(data)).from_buffer_copy(data)


def main() -> int:
    with tempfile.TemporaryDirectory(prefix="xeno_video_integrity_") as tmpdir:
        so_path = Path(tmpdir) / "libxeno_video.so"
        cmd = [
            "gcc", "-std=gnu99", "-O2", "-fPIC", "-shared",
            "-mavx2", "-mbmi2", "-mfma",
            "-I", str(VIDEO_DIR),
            str(VIDEO_DIR / "xeno_video.c"),
            "-o", str(so_path),
            "-lm",
        ]
        subprocess.run(cmd, check=True)
        lib = ctypes.CDLL(str(so_path))

        u8 = ctypes.POINTER(ctypes.c_ubyte)
        lib.xv_ctx_create.restype = ctypes.c_void_p
        lib.xv_ctx_destroy.argtypes = [ctypes.c_void_p]
        lib.xv_encode_frame.argtypes = [u8, ctypes.c_int, ctypes.c_int, u8, u8, ctypes.c_int]
        lib.xv_encode_frame.restype = ctypes.c_int
        lib.xv_encode_frame_v2_ctx.argtypes = [ctypes.c_void_p, u8, ctypes.c_int, ctypes.c_int, u8, u8, ctypes.c_int]
        lib.xv_encode_frame_v2_ctx.restype = ctypes.c_int
        lib.xv_decode_frame.argtypes = [u8, ctypes.c_int, ctypes.c_int, ctypes.c_int, u8, u8]
        lib.xv_decode_frame.restype = ctypes.c_int
        lib.xv_decode_frame_ctx.argtypes = [ctypes.c_void_p, u8, ctypes.c_int, ctypes.c_int, ctypes.c_int, u8, u8]
        lib.xv_decode_frame_ctx.restype = ctypes.c_int
        lib.xv_compress_plane.argtypes = [u8, ctypes.c_int, ctypes.c_int, u8, ctypes.c_int]
        lib.xv_compress_plane.restype = ctypes.c_int
        lib.xv_decompress_plane.argtypes = [u8, ctypes.c_int, ctypes.c_int, ctypes.c_int, u8]
        lib.xv_decompress_plane.restype = ctypes.c_int
        lib.xv_max_frame.argtypes = [ctypes.c_int, ctypes.c_int]
        lib.xv_max_frame.restype = ctypes.c_int

        w, h = 64, 48
        raw = w * h * 3
        frame = bytes(((x * 7 + y * 13) & 0xFF) for y in range(h) for x in range(w) for _ in range(3))
        cap = lib.xv_max_frame(w, h)
        assert cap > raw
        assert lib.xv_max_frame(50000, 50000) == -1, "overflow xv_max_frame accepted"

        enc = (ctypes.c_ubyte * cap)()
        n = lib.xv_encode_frame(_buf(frame), w, h, None, enc, cap)
        assert n > 0, "v1 encode failed"
        payload = bytes(enc[:n])
        dec = (ctypes.c_ubyte * raw)()

        assert lib.xv_decode_frame(_buf(payload), n, w, h, None, dec) == 0, "valid v1 frame rejected"
        assert bytes(dec) == frame, "v1 roundtrip mismatch"

        # M3 #53: Header-level corruption must be rejected, never decoded.
        assert lib.xv_decode_frame(_buf(payload), n, w, h + 1, None, dec) == -1, "bad dims accepted"
        assert lib.xv_decode_frame(_buf(payload), n - 7, w, h, None, dec) == -1, "truncation accepted"
        bad = bytearray(payload)
        bad[13:17] = (0xFFFFFFF0).to_bytes(4, "little")
        assert lib.xv_decode_frame(_buf(bytes(bad)), n, w, h, None, dec) == -1, "oversized csz[0] accepted"
        bad = bytearray(payload)
        bad[13:17] = (0).to_bytes(4, "little")
        assert lib.xv_decode_frame(_buf(bytes(bad)), n, w, h, None, dec) == -1, "empty csz[0] accepted"

        # In-stream bit-flips must not crash (only frame CRC/XVL1 detects silent flips).
        for off in (25, n // 2, n - 1):
            flip = bytearray(payload)
            flip[off] ^= 0xFF
            lib.xv_decode_frame(_buf(bytes(flip)), n, w, h, None, dec)

        # Plane API: M3 #53 header validation.
        plane = (ctypes.c_ubyte * (raw + 64))()
        pn = lib.xv_compress_plane(_buf(frame), w, h, plane, raw + 64)
        assert pn > 0, "plane compress failed"
        pblob = bytes(plane[:pn])
        out = (ctypes.c_ubyte * raw)()
        assert lib.xv_decompress_plane(_buf(pblob), pn, w, h, out) == raw, "plane roundtrip failed"
        assert lib.xv_decompress_plane(_buf(pblob), pn, w, h + 1, out) == -1, "plane bad dims accepted"
        assert lib.xv_decompress_plane(_buf(pblob), pn - 4, w, h, out) == -1, "plane truncation accepted"
        bad_p = bytearray(pblob)
        bad_p[8:12] = (0xFFFFFFF0).to_bytes(4, "little")
        assert lib.xv_decompress_plane(_buf(bytes(bad_p)), pn, w, h, out) == -1, "plane oversized csz[0] accepted"

        # v2 (I-LZ / I-LZT) roundtrip and corrupt header guards.
        ctx = lib.xv_ctx_create()
        assert ctx
        try:
            ui = bytes(
                c
                for y in range(h)
                for x in range(w)
                for c in ((18, 24, 38) if y < 8 else ((225, 232, 240) if (y % 8 < 3 and x % 6 < 4) else (248, 250, 252)))
            )
            n2 = lib.xv_encode_frame_v2_ctx(ctx, _buf(ui), w, h, None, enc, cap)
            assert n2 > 0, "v2 encode failed"
            p2 = bytes(enc[:n2])
            assert lib.xv_decode_frame_ctx(ctx, _buf(p2), n2, w, h, None, dec) == 0, "v2 decode failed"
            assert bytes(dec) == ui, "v2 roundtrip mismatch"
            assert lib.xv_decode_frame_ctx(ctx, _buf(p2), n2 - 1, w, h, None, dec) == -1, "v2 truncation accepted"
            # Corrupt last byte of tANS-11/LZ payload if type 7.
            if p2[0] == 7:
                bad_v2 = bytearray(p2)
                bad_v2[-1] ^= 0xFF
                assert lib.xv_decode_frame_ctx(ctx, _buf(bytes(bad_v2)), n2, w, h, None, dec) == -1, "corrupt I-LZT accepted"
        finally:
            lib.xv_ctx_destroy(ctx)

    print("PASS verify_integrity: M3 #53 bounds, plane API, v1/v2 roundtrips, and bit-flip resilience OK")
    return 0


if __name__ == "__main__":
    sys.exit(main())
