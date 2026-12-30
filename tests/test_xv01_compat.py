#!/usr/bin/env python3
"""Pure-stdlib backward-compatibility verifier for committed data/screen.xv (XV01).

Compiles video/xeno_video.c strictly outside the repo and decodes every frame
of data/screen.xv (including legacy type-0 intra and type-4 P-plane frames)
without requiring NumPy or OpenCV.
"""
from __future__ import annotations

import ctypes
from pathlib import Path
import struct
import subprocess
import sys
import tempfile

REPO_ROOT = Path(__file__).resolve().parent.parent
VIDEO_DIR = REPO_ROOT / "video"
SCREEN_XV = REPO_ROOT / "data" / "screen.xv"
HDR = struct.Struct("<4sIIIII")


def main() -> int:
    if not SCREEN_XV.is_file():
        print(f"MISSING {SCREEN_XV}", file=sys.stderr)
        return 1

    blob = SCREEN_XV.read_bytes()
    magic, w, h, fps, keyint, n_frames = HDR.unpack_from(blob, 0)
    assert magic == b"XV01", f"unexpected magic {magic!r}"
    assert w > 0 and h > 0 and n_frames > 0
    raw = w * h * 3

    with tempfile.TemporaryDirectory(prefix="xeno_xv01_") as tmpdir:
        so_path = Path(tmpdir) / "libxeno_video.so"
        subprocess.run(
            [
                "gcc", "-std=gnu99", "-O2", "-fPIC", "-shared",
                "-mavx2", "-mbmi2", "-mfma",
                "-I", str(VIDEO_DIR),
                str(VIDEO_DIR / "xeno_video.c"),
                "-o", str(so_path), "-lm",
            ],
            check=True,
        )
        lib = ctypes.CDLL(str(so_path))
        u8 = ctypes.POINTER(ctypes.c_ubyte)
        lib.xv_decode_frame.argtypes = [u8, ctypes.c_int, ctypes.c_int, ctypes.c_int, u8, u8]
        lib.xv_decode_frame.restype = ctypes.c_int
        lib.xv_decompress_plane.argtypes = [u8, ctypes.c_int, ctypes.c_int, ctypes.c_int, u8]
        lib.xv_decompress_plane.restype = ctypes.c_int

        pos = HDR.size
        prev_buf = None
        counts: dict[int, int] = {}
        plane_buf = (ctypes.c_ubyte * raw)()
        out_buf = (ctypes.c_ubyte * raw)()

        for idx in range(n_frames):
            assert pos + 5 <= len(blob), f"truncated frame {idx} header"
            ftype = blob[pos]
            psz = struct.unpack_from("<I", blob, pos + 1)[0]
            assert pos + 5 + psz <= len(blob), f"truncated frame {idx} payload"
            payload = blob[pos : pos + 5 + psz]
            pos += 5 + psz
            counts[ftype] = counts.get(ftype, 0) + 1

            inner = payload[5:]
            if ftype == 4:
                assert prev_buf is not None, f"frame {idx}: type 4 without prev"
                assert len(inner) >= 5 and inner[0] == 4
                iln = struct.unpack_from("<I", inner, 1)[0]
                assert 5 + iln == len(inner), f"frame {idx}: inner len mismatch"
                p_in = (ctypes.c_ubyte * iln).from_buffer_copy(inner[5:])
                rc = lib.xv_decompress_plane(p_in, iln, w, h, plane_buf)
                assert rc == raw, f"frame {idx}: xv_decompress_plane returned {rc}"
                # (plane - 128 + prev) mod 256
                p_b = bytes(plane_buf)
                pr_b = bytes(prev_buf)
                dec = bytes(((p_b[k] - 128 + pr_b[k]) & 0xFF) for k in range(raw))
                out_buf = (ctypes.c_ubyte * raw).from_buffer_copy(dec)
            else:
                in_c = (ctypes.c_ubyte * len(inner)).from_buffer_copy(inner)
                rc = lib.xv_decode_frame(in_c, len(inner), w, h, prev_buf, out_buf)
                assert rc == 0, f"frame {idx}: xv_decode_frame returned {rc} (type={ftype})"

            prev_buf = (ctypes.c_ubyte * raw).from_buffer_copy(bytes(out_buf))

        assert pos == len(blob), f"trailing bytes: {len(blob) - pos}"

    print(f"PASS XV01 compat: {SCREEN_XV.name} ({w}x{h}, {fps}fps, keyint={keyint}) -> {n_frames}/{n_frames} OK types={counts}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
