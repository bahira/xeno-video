#!/usr/bin/env python3
"""xeno_dataset.py — Zero-extra-dep ML Dataset, pre-decode filter, and sparse-patch helper for .xv2 shards.

Designed for GUI / computer-use / terminal agent SFT, RL, and imitation learning:
  - Header & IDX1/XVE2 footer verified via native XVL1 CRC32C (fail-closed).
  - Zero-decode `scan_frames()` extracts frame types, dead `skip` frames, and exact
    `P-SCRL` vertical scroll deltas (`dy`) without decompressing pixels or tANS-11.
  - `get_frame(i)` uses O(log K) keyframe seek with a 1-slot sequential cache.
  - `changed_patch_mask()` isolates modified ViT/VLM patches for sparse visual updates.
  - Optional lazy adapters for NumPy (`to_numpy`) and PyTorch (`to_torch_dataset`).

CLI:
  python3 video/xeno_dataset.py scan     <shard.xv2>
  python3 video/xeno_dataset.py manifest <shard.xv2> <out.jsonl> [--patches] [--patch-size 16]
  python3 video/xeno_dataset.py bench    <shard.xv2> [--patch-size 16]
"""
from __future__ import annotations

import argparse
from bisect import bisect_right
from dataclasses import asdict, dataclass
import hashlib
import json
from pathlib import Path
import struct
import sys
import time
from typing import Any, Dict, Iterator, List, Optional, Sequence, Tuple

VIDEO_DIR = Path(__file__).resolve().parent
if str(VIDEO_DIR) not in sys.path:
    sys.path.insert(0, str(VIDEO_DIR))

from xeno_swarm_visual import FRAME_TYPE_NAMES, XVL_HDR, XVL_MAGIC, XenoVideoNative  # noqa: E402

XV2_MAGIC = b"XV2\x01"
XV2_HDR_FMT = "<4sIIIII"  # magic, w, h, fps, keyint, n_frames (24B + 4B crc)
XV2_HDR_SIZE = 28
XV2_IDX_MAGIC = 0x31584449  # 'IDX1'
XV2_END_MAGIC = 0x32455658  # 'XVE2'
INTRA_TYPES = frozenset((0, 2, 5, 7))
INTER_TYPES = frozenset((1, 3, 4, 6, 8, 9))


@dataclass(frozen=True)
class Xv2FrameMeta:
    frame_idx: int
    offset: int
    tile_len: int
    crc32c: int
    frame_type: int
    type_name: str
    is_intra: bool
    is_skip: bool
    scroll_dy: Optional[int]


def changed_patch_mask(
    prev_rgb: bytes,
    cur_rgb: bytes,
    w: int,
    h: int,
    patch_size: int = 16,
) -> Dict[str, Any]:
    """Compute exact changed ViT/VLM patch mask between two RGB24 frames (zero NumPy)."""
    if patch_size <= 0:
        raise ValueError("patch_size must be > 0")
    raw = w * h * 3
    if len(prev_rgb) != raw or len(cur_rgb) != raw:
        raise ValueError(f"Expected {raw} RGB24 bytes per frame")

    gw = (w + patch_size - 1) // patch_size
    gh = (h + patch_size - 1) // patch_size
    total = gw * gh
    if prev_rgb == cur_rgb:
        return {
            "patch_size": patch_size,
            "grid_h": gh,
            "grid_w": gw,
            "total_patches": total,
            "active_patches": 0,
            "active_ratio": 0.0,
            "coords": [],
            "flat_mask": [0] * total,
        }

    stride = w * 3
    coords: List[Tuple[int, int]] = []
    flat_mask = [0] * total
    for py in range(gh):
        y0 = py * patch_size
        y1 = min(h, y0 + patch_size)
        for px in range(gw):
            x0 = px * patch_size
            b0 = x0 * 3
            b1 = min(w, x0 + patch_size) * 3
            dirty = False
            for y in range(y0, y1):
                ro = y * stride
                if prev_rgb[ro + b0 : ro + b1] != cur_rgb[ro + b0 : ro + b1]:
                    dirty = True
                    break
            if dirty:
                coords.append((py, px))
                flat_mask[py * gw + px] = 1

    active = len(coords)
    return {
        "patch_size": patch_size,
        "grid_h": gh,
        "grid_w": gw,
        "total_patches": total,
        "active_patches": active,
        "active_ratio": round(active / total, 6) if total else 0.0,
        "coords": coords,
        "flat_mask": flat_mask,
    }


def rgb_to_numpy(rgb: bytes, w: int, h: int) -> Any:
    """Convert raw RGB24 bytes to an (H, W, 3) uint8 numpy array (lazy import)."""
    try:
        import numpy as np
    except ImportError as exc:
        raise ImportError("numpy is required for rgb_to_numpy (`pip install numpy`)") from exc
    return np.frombuffer(rgb, dtype=np.uint8).reshape((h, w, 3)).copy()


class Xv2Dataset:
    """Random-access ML dataset reader over a canonical `.xv2` shard."""

    def __init__(
        self,
        path: str | Path,
        *,
        native: Optional[XenoVideoNative] = None,
        verify_crc: bool = True,
    ) -> None:
        self.path = Path(path)
        self.native = native or XenoVideoNative()
        self.verify_crc = verify_crc
        self._fp = self.path.open("rb")
        self._last_idx: int = -1
        self._last_rgb: Optional[bytes] = None
        self._meta_cache: Optional[List[Xv2FrameMeta]] = None

        hdr_bytes = self._fp.read(XV2_HDR_SIZE)
        if len(hdr_bytes) != XV2_HDR_SIZE:
            self.close()
            raise ValueError(f"Truncated XV2 header in {self.path}")
        magic, w, h, fps, keyint, n_frames = struct.unpack_from(XV2_HDR_FMT, hdr_bytes, 0)
        hdr_crc = struct.unpack_from("<I", hdr_bytes, 24)[0]
        if magic != XV2_MAGIC:
            self.close()
            raise ValueError(f"Invalid XV2 magic in {self.path}: {magic!r}")
        if not self.native.verify_tile(hdr_bytes[:24], (XVL_MAGIC, 24, hdr_crc)):
            self.close()
            raise ValueError(f"XV2 header CRC32C mismatch in {self.path}")
        if w == 0 or h == 0:
            self.close()
            raise ValueError(f"Invalid XV2 dimensions {w}x{h}")

        self.width = int(w)
        self.height = int(h)
        self.fps = int(fps)
        self.keyint = int(keyint)
        self.n_frames = int(n_frames)
        self.raw_bytes = self.width * self.height * 3
        self.keys: List[Tuple[int, int]] = self._read_index()
        self._key_indices: List[int] = [k[0] for k in self.keys]

    def _read_index(self) -> List[Tuple[int, int]]:
        self._fp.seek(0, 2)
        fsz = self._fp.tell()
        if fsz < XV2_HDR_SIZE + 24:
            return []
        self._fp.seek(fsz - 16, 0)
        tail = self._fp.read(16)
        if len(tail) != 16:
            return []
        idx_off, stored_crc, end_magic = struct.unpack("<QII", tail)
        if end_magic != XV2_END_MAGIC or idx_off < XV2_HDR_SIZE or idx_off >= fsz - 16:
            return []
        body_len = fsz - 8 - idx_off
        if body_len < 16 or body_len > 64 * 1024 * 1024:
            return []
        self._fp.seek(idx_off, 0)
        body = self._fp.read(body_len)
        if len(body) != body_len:
            return []
        if not self.native.verify_tile(body, (XVL_MAGIC, body_len, stored_crc)):
            raise ValueError(f"XV2 IDX1 footer CRC32C mismatch in {self.path}")
        idx_magic, n_keys = struct.unpack_from("<II", body, 0)
        if idx_magic != XV2_IDX_MAGIC or 8 + n_keys * 12 + 8 != body_len:
            raise ValueError(f"Corrupt XV2 IDX1 footer layout in {self.path}")
        out: List[Tuple[int, int]] = []
        for i in range(n_keys):
            fidx, off = struct.unpack_from("<IQ", body, 8 + i * 12)
            out.append((int(fidx), int(off)))
        return out

    def close(self) -> None:
        if getattr(self, "_fp", None) is not None:
            self._fp.close()
            self._fp = None  # type: ignore[assignment]

    def __enter__(self) -> "Xv2Dataset":
        return self

    def __exit__(self, *_exc: object) -> None:
        self.close()

    def __len__(self) -> int:
        return self.n_frames

    def scan_frames(self, *, force: bool = False) -> List[Xv2FrameMeta]:
        """Zero-decode scan of all frame headers, skip flags, and P-SCRL `dy` labels."""
        if self._meta_cache is not None and not force:
            return self._meta_cache
        metas: List[Xv2FrameMeta] = []
        pos = XV2_HDR_SIZE
        for idx in range(self.n_frames):
            self._fp.seek(pos, 0)
            xh = self._fp.read(XVL_HDR.size)
            if len(xh) != XVL_HDR.size:
                raise ValueError(f"Truncated XVL1 header at frame {idx}")
            magic, tile_len, crc = XVL_HDR.unpack(xh)
            if magic != XVL_MAGIC or tile_len < 5:
                raise ValueError(f"Invalid XVL1 record at frame {idx}")
            peek_n = min(tile_len, 17)
            peek = self._fp.read(peek_n)
            if len(peek) != peek_n:
                raise ValueError(f"Truncated frame packet at frame {idx}")
            ftype = peek[0]
            scroll_dy: Optional[int] = None
            if ftype == 9 and len(peek) >= 17:
                scroll_dy = int(struct.unpack_from("<i", peek, 13)[0])
            metas.append(
                Xv2FrameMeta(
                    frame_idx=idx,
                    offset=pos,
                    tile_len=int(tile_len),
                    crc32c=int(crc),
                    frame_type=ftype,
                    type_name=FRAME_TYPE_NAMES.get(ftype, str(ftype)),
                    is_intra=(ftype in INTRA_TYPES),
                    is_skip=(ftype == 3),
                    scroll_dy=scroll_dy,
                )
            )
            pos += XVL_HDR.size + tile_len
        self._meta_cache = metas
        return metas

    def active_indices(self) -> List[int]:
        """Return non-skip frame indices without decoding any pixel data."""
        return [m.frame_idx for m in self.scan_frames() if not m.is_skip]

    def scroll_events(self) -> List[Tuple[int, int]]:
        """Extract `(frame_idx, dy)` labels directly from `P-SCRL` packet headers."""
        return [(m.frame_idx, m.scroll_dy) for m in self.scan_frames() if m.scroll_dy is not None]

    def _seek_start(self, target_idx: int) -> Tuple[int, int]:
        if self._key_indices:
            pos = bisect_right(self._key_indices, target_idx) - 1
            if pos >= 0:
                return self.keys[pos]
        return (0, XV2_HDR_SIZE)

    def _read_and_decode_next(self, idx: int, prev: Optional[bytes]) -> Tuple[bytes, int, int]:
        xh = self._fp.read(XVL_HDR.size)
        if len(xh) != XVL_HDR.size:
            raise ValueError(f"Truncated XVL1 header at frame {idx}")
        magic, tile_len, crc = XVL_HDR.unpack(xh)
        if magic != XVL_MAGIC or tile_len < 5:
            raise ValueError(f"Invalid XVL1 record at frame {idx}")
        pkt = self._fp.read(tile_len)
        if len(pkt) != tile_len:
            raise ValueError(f"Truncated payload at frame {idx}")
        if self.verify_crc and not self.native.verify_tile(pkt, (magic, tile_len, crc)):
            raise ValueError(f"XVL1 CRC32C mismatch at frame {idx} (len={tile_len})")
        ftype = pkt[0]
        ref = prev if ftype in INTER_TYPES else None
        rgb = self.native.decode_frame(pkt, self.width, self.height, ref)
        return rgb, ftype, tile_len

    def get_frame(self, idx: int) -> bytes:
        """Decode frame `idx` bit-exact via O(log K) IDX1 seek (or 1-slot sequential cache)."""
        if idx < 0 or idx >= self.n_frames:
            raise IndexError(f"Frame index {idx} out of range [0, {self.n_frames})")
        if idx == self._last_idx and self._last_rgb is not None:
            return self._last_rgb

        if self._last_idx >= 0 and idx == self._last_idx + 1 and self._last_rgb is not None:
            cur, _, _ = self._read_and_decode_next(idx, self._last_rgb)
            self._last_idx = idx
            self._last_rgb = cur
            return cur

        start_idx, start_off = self._seek_start(idx)
        self._fp.seek(start_off, 0)
        prev: Optional[bytes] = None
        cur: Optional[bytes] = None
        for i in range(start_idx, idx + 1):
            cur, _, _ = self._read_and_decode_next(i, prev)
            prev = cur
        assert cur is not None
        self._last_idx = idx
        self._last_rgb = cur
        return cur

    def get_transition(
        self,
        idx: int,
        *,
        patch_size: int = 16,
    ) -> Tuple[bytes, bytes, Dict[str, Any]]:
        """Return `(s_t, s_{t+1}, meta)` for RL/SFT transition learning."""
        if idx < 0 or idx + 1 >= self.n_frames:
            raise IndexError(f"Transition index {idx} out of range [0, {self.n_frames - 1})")
        metas = self.scan_frames()
        prev = self.get_frame(idx)
        cur = self.get_frame(idx + 1)
        pm = changed_patch_mask(prev, cur, self.width, self.height, patch_size=patch_size)
        m = metas[idx + 1]
        return prev, cur, {
            "frame_idx": idx,
            "next_idx": idx + 1,
            "type": m.type_name,
            "is_skip": m.is_skip,
            "scroll_dy": m.scroll_dy,
            "active_patches": pm["active_patches"],
            "total_patches": pm["total_patches"],
            "active_patch_ratio": pm["active_ratio"],
            "coords": pm["coords"],
        }

    def iter_clips(
        self,
        clip_len: int = 4,
        *,
        stride: int = 1,
        drop_skips: bool = True,
    ) -> Iterator[Tuple[List[bytes], List[Xv2FrameMeta]]]:
        """Stream fixed-length clips, optionally skipping dead `type 3` frames."""
        if clip_len <= 0 or stride <= 0:
            raise ValueError("clip_len and stride must be > 0")
        indices = self.active_indices() if drop_skips else list(range(self.n_frames))
        metas = self.scan_frames()
        for start in range(0, len(indices) - clip_len + 1, stride):
            win = indices[start : start + clip_len]
            yield [self.get_frame(i) for i in win], [metas[i] for i in win]

    def export_manifest(
        self,
        out_jsonl: str | Path,
        *,
        compute_patches: bool = False,
        patch_size: int = 16,
    ) -> Dict[str, Any]:
        """Write JSONL curation manifest (ready for SFT/RL dataset filtering)."""
        metas = self.scan_frames()
        out_p = Path(out_jsonl)
        out_p.parent.mkdir(parents=True, exist_ok=True)
        prev_rgb: Optional[bytes] = None
        patch_ratios: List[float] = []
        with out_p.open("w", encoding="utf-8") as fw:
            for m in metas:
                rec: Dict[str, Any] = asdict(m)
                rec["shard"] = str(self.path)
                if compute_patches:
                    cur_rgb = self.get_frame(m.frame_idx)
                    rec["raw_sha256"] = hashlib.sha256(cur_rgb).hexdigest()
                    if prev_rgb is not None:
                        pm = changed_patch_mask(prev_rgb, cur_rgb, self.width, self.height, patch_size=patch_size)
                        rec["active_patches"] = pm["active_patches"]
                        rec["total_patches"] = pm["total_patches"]
                        rec["active_patch_ratio"] = pm["active_ratio"]
                        patch_ratios.append(pm["active_ratio"])
                    prev_rgb = cur_rgb
                fw.write(json.dumps(rec) + "\n")
        return {
            "manifest": str(out_p),
            "frames": len(metas),
            "active_frames": sum(1 for m in metas if not m.is_skip),
            "scroll_events": sum(1 for m in metas if m.scroll_dy is not None),
            "mean_active_patch_ratio": round(sum(patch_ratios) / len(patch_ratios), 4) if patch_ratios else None,
        }

    def to_torch_dataset(self, *, drop_skips: bool = False, as_chw: bool = True) -> Any:
        """Return a lazy `torch.utils.data.Dataset` wrapping this `.xv2` shard."""
        try:
            import numpy as np
            import torch
            from torch.utils.data import Dataset
        except ImportError as exc:
            raise ImportError("torch and numpy are required (`pip install torch numpy`)") from exc

        parent = self
        indices = parent.active_indices() if drop_skips else list(range(parent.n_frames))
        metas = parent.scan_frames()

        class _Xv2TorchDataset(Dataset):  # type: ignore[misc]
            def __len__(self) -> int:
                return len(indices)

            def __getitem__(self, item: int) -> Dict[str, Any]:
                fidx = indices[item]
                rgb = parent.get_frame(fidx)
                arr = np.frombuffer(rgb, dtype=np.uint8).reshape((parent.height, parent.width, 3)).copy()
                ten = torch.from_numpy(arr)
                if as_chw:
                    ten = ten.permute(2, 0, 1).contiguous()
                m = metas[fidx]
                return {
                    "frame": ten,
                    "frame_idx": fidx,
                    "type": m.frame_type,
                    "scroll_dy": 0 if m.scroll_dy is None else m.scroll_dy,
                }

        return _Xv2TorchDataset()


def _cli(argv: Optional[Sequence[str]] = None) -> int:
    ap = argparse.ArgumentParser(description="ML dataset loader, metadata scanner & manifest builder for .xv2")
    sub = ap.add_subparsers(dest="cmd", required=True)

    p_scan = sub.add_parser("scan", help="Zero-decode header scan (types, skips, P-SCRL dy)")
    p_scan.add_argument("shard", type=Path)

    p_man = sub.add_parser("manifest", help="Export JSONL curation manifest")
    p_man.add_argument("shard", type=Path)
    p_man.add_argument("out", type=Path)
    p_man.add_argument("--patches", action="store_true")
    p_man.add_argument("--patch-size", type=int, default=16)

    p_bench = sub.add_parser("bench", help="Measure scan, seek, decode, and active patch ratio")
    p_bench.add_argument("shard", type=Path)
    p_bench.add_argument("--patch-size", type=int, default=16)

    args = ap.parse_args(argv)
    with Xv2Dataset(args.shard) as ds:
        if args.cmd == "scan":
            t0 = time.perf_counter()
            metas = ds.scan_frames()
            scan_ms = (time.perf_counter() - t0) * 1000.0
            counts: Dict[str, int] = {}
            for m in metas:
                counts[m.type_name] = counts.get(m.type_name, 0) + 1
            print(json.dumps({
                "shard": str(args.shard),
                "viewport": [ds.width, ds.height],
                "frames": ds.n_frames,
                "active_frames": sum(1 for m in metas if not m.is_skip),
                "index_keys": len(ds.keys),
                "types": counts,
                "scroll_events": ds.scroll_events(),
                "scan_ms": round(scan_ms, 3),
            }, indent=2))
            return 0
        if args.cmd == "manifest":
            print(json.dumps(ds.export_manifest(args.out, compute_patches=args.patches, patch_size=args.patch_size), indent=2))
            return 0
        if args.cmd == "bench":
            t0 = time.perf_counter()
            metas = ds.scan_frames()
            scan_ms = (time.perf_counter() - t0) * 1000.0
            t1 = time.perf_counter()
            frames = [ds.get_frame(i) for i in range(ds.n_frames)]
            seq_ms = (time.perf_counter() - t1) * 1000.0
            raw_total = ds.n_frames * ds.raw_bytes
            ratios = []
            for i in range(1, ds.n_frames):
                ratios.append(changed_patch_mask(frames[i - 1], frames[i], ds.width, ds.height, patch_size=args.patch_size)["active_ratio"])
            mid = ds.n_frames // 2
            ds._last_idx, ds._last_rgb = -1, None
            t2 = time.perf_counter()
            _ = ds.get_frame(mid)
            seek_ms = (time.perf_counter() - t2) * 1000.0
            print(json.dumps({
                "shard": str(args.shard),
                "viewport": [ds.width, ds.height],
                "frames": ds.n_frames,
                "raw_mib": round(raw_total / 1048576.0, 2),
                "file_bytes": args.shard.stat().st_size,
                "pct_raw": round(100.0 * args.shard.stat().st_size / raw_total, 3),
                "scan_ms": round(scan_ms, 3),
                "seq_decode_ms": round(seq_ms, 2),
                "seq_decode_fps": round(ds.n_frames / (seq_ms / 1000.0), 2) if seq_ms > 0 else 0.0,
                "seq_decode_mib_s": round((raw_total / 1048576.0) / (seq_ms / 1000.0), 2) if seq_ms > 0 else 0.0,
                "random_seek_mid_ms": round(seek_ms, 2),
                "scroll_events": len([m for m in metas if m.scroll_dy is not None]),
                "skip_frames": len([m for m in metas if m.is_skip]),
                "patch_size": args.patch_size,
                "mean_active_patch_ratio": round(sum(ratios) / len(ratios), 4) if ratios else 0.0,
            }, indent=2))
            return 0
    return 2


if __name__ == "__main__":
    raise SystemExit(_cli())
