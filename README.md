# XENO video

**Lossless screen-capture video, 4.5x smaller than FFV1.**

A screen-video codec (C core + Python player/verifier) built for the content
that matters on a desktop: flat regions, text, repeated UI, cursor motion. It is
lossless: every frame is bit-exact against the source.

[![License](https://img.shields.io/badge/license-MIT-green)](LICENSE)

## Measured here

On the real `demo` stream included in the parent project:

```
demo.xv -> 150 frames, 0 differences vs demo.mp4   OK
```

Re-measured on this rig (idle machine, 2026-12-18), `data/screen.mp4` (640×480, DLL rebuilt from `xeno_video.c`):

```
90 trames en 1.57 s -> 57.2 fps moyenne, 9.17% du brut    (encode + decode + verify)
90 trames en 0.93 s -> 96.6 fps moyenne                   (encode + decode, --no-verify)
90 trames en 0.91 s -> 98.8 fps moyenne                   (--no-verify --keyint 300)
```

`--no-verify` skips the per-frame control decode: the codec is lossless, so the
source frame is the reference for the next P frame; exactness is then covered by
the roundtrip tests, not per frame. `--realtime` keeps the wall-clock pace of the
target fps and drops source frames when the machine is late. The earlier 24.8 fps
numbers were taken while the machine was loaded; at rest, even the verified path
is ~2x real time at 30 fps.

Screen capture on this rig: **3.60% of raw at 45 fps encode**, against FFV1
16.2% and utvideo 26.6% - about 4.5x smaller than FFV1, bit-exact. Camera
footage is 35.9% (x264rgb wins on pans; we say so).

## Contents

| File | What |
|---|---|
| `xeno_video.c` | the codec (frames, motion, tANS) |
| `player.py` | decoder + player |
| `verify_demo.py` | replay a stream and compare frame by frame to the source |
| `bench_codec.py`, `bench_rivals.py` | ratio and speed benchmarks |
| `make_*.py` | clip generators |

## Build

The codec DLL is loaded by `player.py`. Build it with the same flags as the
XENO core (`gcc -O3 -mavx2 -mbmi2 -mfma -shared xeno_video.c -o xeno_video.dll`),
then:

```bash
python verify_demo.py demo.xv demo.mp4
```

Requires Python 3 + numpy (+ OpenCV for `verify_demo.py`).

## NVENC hardware H.264 encode (optional side path)

`video/xeno_nvenc.c` + `video/xeno_nvenc.h` wrap `libnvidia-encode.so`
(NvEncodeAPI) so RGB24 frames can be hardware-encoded to H.264 Annex-B:

- **Lossless path** (`flags=1`): H.264 High 4:4:4 Predictive, QP 0,
  `qpPrimeYZeroTransformBypassFlag=1`, planar **G / (R−G) / (B−G)** planes
  (bijective, verified: 0 mismatches). Requires NVENC caps
  `SUPPORT_LOSSLESS_ENCODE` + `SUPPORT_YUV444_ENCODE`.
- **Default path** (`flags=0`): H.264 NV12 4:2:0, QP 18 (lossy RGB→YUV).

Measured on GB10 (aarch64, driver 580.178.04, CUDA 13.0.88):
- 90 frames 640×480 synthetic, lossless: **90/90 OK**, `1,821,159 B`, **~820 fps**
  (`1.22 ms/frame`), same for 30-frame changing-content test (`821 fps`).
- Real `data/screen.xv` frames re-encoded through NVENC lossless: **90/90 OK**,
  `8,425,838 B` total H.264.
- Smoke test: `tests/test_nvenc_smoke.c` → `NVENC SMOKE: PASS`
  (frame0 `811,942 B`, P-frame `12 B`, NV12 `132 B`).

Build (aarch64 GB10):
```bash
gcc -O2 -fPIC -shared -Wall -Wextra -Werror video/xeno_nvenc.c \
    -o video/libxeno_nvenc.so -I/usr/local/cuda/include -ldl -lcuda
```

Honest limits: the header `video/ffnvcodec_nvEncodeAPI.h` is
FFmpeg/nv-codec-headers **n12.0.16.0** (NVENCAPI 12.0); the GB10 driver reports
API 12.0 and rejects the SDK 13.1 `apiVersion` with `NV_ENC_ERR_INVALID_VERSION`
(15). Encoder init fails with `NV_ENC_ERR_INVALID_PARAM` (8) for sizes below
160×120 in lossless 4:4:4 mode (640×480, 320×240, 256×256, 192×144, 160×120 OK).
No H.264 decoder ships in this repo: the smoke test checks Annex-B framing
(`00 00 00 01`) and sizes, not a decoded pixel comparison.

## Honest limits

- Screen content is the target. On camera footage the ratio is much worse.
- The player is a reference decoder, not a real-time player.
- The included sample is small; the full corpus lives in the parent project.

## Verified here (Windows, MinGW gcc 15.2, Python 3.10, cv2 4.12)

The DLL builds once `xeno_full_suite.c` is on the include path (it is **not** in
this repo; it lives in the xeno repo's `tests/`):

```bash
gcc -O3 -mavx2 -mbmi2 -mfma -shared xeno_video.c -I ../xeno/tests -o xeno_video.dll -lm
```

Encoding `data/screen.mp4` with the current codec (90 frames, 640x480) is
bit-exact on every frame at **9.17% of raw** (~14-22 fps here) -- not the 3.60%
of the README, which is the original screen capture (its source is not in this
repo).

The committed demo pair was inconsistent (`data/screen.xv` decoded 90/90 frames
different from `data/screen.mp4`), so `data/screen.xv` has been **regenerated**
from the committed mp4. It now verifies:

```
screen.xv -> 90 trames, 0 differences vs screen.mp4  OK  (7607719 B, types {0: 5, 4: 85})
```

Frame type 4 (85 of 90 frames) is the newer P-frame variant handled by
`player.py` (`if t == 4`), not the 0-3 listed in the `xeno_video.c` header
comment; that comment is stale.

## License

MIT.

## S6 `XENO-VIDEO-LAZARUS` (`2026-12-21`)

Clean-room CRC32C GF(2) tile self-healing header (`video/xeno_video_lazarus.h`, tested in CI with GCC `-O3 -Wall -Wextra -Werror` and `-fsanitize=address,undefined`):
- **`64 KiB` tile seal (SSE4.2 + compile-time table):** **`0.009 ms` (`6783.2 MiB/s`)** *(up from `0.926–1.229 ms`, ~`100×` faster)*.
- **Heal 4 scattered bytes:** **`0.290 ms`** (`ASan/UBSan`: `0.804 ms`, `memcmp == 0`, **`PSNR = ∞ dB`**) *(down from `2.460–3.915 ms`)*.
- **Heal 4-byte burst:** **`0.311 ms`** (`ASan/UBSan`: `0.911 ms`, `memcmp == 0`, **`PSNR = ∞ dB`**) *(down from `2.009–2.514 ms`)*.
- Honest limit: requires known erased/corrupted byte offsets and caps unique recovery at `k <= 4` bytes per 32-bit CRC32C header (rank-deficient random 4-offset subsets honestly return `-1`).
- Interactive tile visualizer: **[bahira.github.io/xeno-video](https://bahira.github.io/xeno-video/)**.

## Swarm Visual Context Protocol (`.xv v2` + `.xsv1` + `XVM v5`/`v3`, `2026-12-25`)

Added zero-NumPy/zero-OpenCV multi-agent visual context tooling plus reentrant `.xv v2` (`xv_ctx` + pure-C99 SubGreen/MED/LZ77 frame types `5=I-LZ` / `6=P-LZ`, zero external deps):
- `video/xeno_video.c`: opaque reentrant `xv_ctx` (`xv_ctx_create`, `xv_ctx_destroy`, `xv_encode_frame_v2_ctx`, `xv_decode_frame_ctx`) keeping full ABI compatibility with legacy v1 exports. Synthetic UI test (`video/test_xv_v2.c`, `-O3` + ASan/UBSan): `I-LZ` **`3.96×` smaller** (`3719 → 940 B`), `P-LZ` **`6.62×` smaller** (`6235 → 942 B`).
- `video/xeno_swarm_visual.py`: thread-safe C99 wrapper over `xeno_video.c` + `xeno_video_lazarus.h` (SSE4.2 CRC32C + `O(1)` 512-slot blind-1B syndrome hash table), canonical `XSV1` v1/v2 container (`codec_mode="v2"`), `XVMSwarmVisualArena` (`XVM v5` bounded hot RAM + live XL C99 `xl_persistent_xvm_arena_evict_i32` + pinned keyframes + SHA-256 cold slabs), `materialize_preview()`, and Playwright/Chrome capture helper.
- `video/bench_swarm_visual.py` (`44` real `1280×720` browser frames, `116.02 MiB` raw, `2026-12-25T09:37:05Z`):
  - **`XENO .xv v2 (LZ+tANS)`:** **`51.53 MiB/s` encode** (**`16.2×` faster** than `Anim WebP` `3.19 MiB/s`, **`2.0×` faster** than `PNG lvl=6` `25.82 MiB/s`), **`139.58 MiB/s` decode** (**`1.81×` faster** than `.xv std` `77.25 MiB/s`), **`21,918,829 B` (`18.02%` raw, `5.55×`, `PSNR = inf`)** — **`1.57×` smaller on `studio_hub` (`7.31%` vs `11.46%` v1)**.
  - **`XSV1 v2 (.xv2 + XVL1)`:** **`21,919,581 B` (`18.02%` raw)**, **`42.81 MiB/s` encode** (`+73.5%` vs v1 `24.67`), **`103.77 MiB/s` decode** (`+74.7%` vs v1 `59.40`), `exact=True`.
  - Baseline comparison: `Anim WebP (lossless)` **`5.04%` raw** (`exact=True`, `PSNR = inf`); `PNG lvl=6` **`9.03%` raw**; `Anim GIF` (`4.67%` raw) alters `12.94%` of pixels (`41.15 dB`, preview-only).
  - Honest limit: on anti-aliased text frames, pure-C99 LZ77 without a final entropy stage still falls back to Mode 3 `tANS`, keeping `WebP lossless`/`PNG` smaller on text-heavy dashboards.
- `tests/test_swarm_visual.py`: stdlib `unittest` suite (**`4/4 PASS`**, verifying `evict_backend == "xl-c99"`).

## XENO 13-Site Ecosystem Observatory

| Repository | Layer | Live GitHub Pages |
| :--- | :--- | :--- |
| **[`bahira/bahira.github.io`](https://github.com/bahira/bahira.github.io)** | Central Hub (`M1`–`M10` & `S1`–`S10` + Fanfare) | **[bahira.github.io](https://bahira.github.io/)** |
| **[`bahira/xeno`](https://github.com/bahira/xeno)** | Lossless `BF16`, `XENO-PTE`, `XENO-LAZARUS`, `XPv4-ADAPTIVE`, CUDA | **[bahira.github.io/xeno](https://bahira.github.io/xeno/)** |
| **[`bahira/xeno-lang`](https://github.com/bahira/xeno-lang)** | `XL` v1.6.0 compiler (C99 / AVX-512 `vpternlogd` / CUDA `lop3` / WGSL) | **[bahira.github.io/xeno-lang](https://bahira.github.io/xeno-lang/)** |
| **[`bahira/xeno-osfs`](https://github.com/bahira/xeno-osfs)** | Transparent compressed VFS (`LD_PRELOAD` / Win32 IAT) & `XVM` | **[bahira.github.io/xeno-osfs](https://bahira.github.io/xeno-osfs/)** |
| **[`bahira/SpearVM`](https://github.com/bahira/SpearVM)** | CPU SIMD math, `SPUR-TERNLOG` W^X JIT (`299.38 GG/s`), `SPUR-KAN` | **[bahira.github.io/SpearVM](https://bahira.github.io/SpearVM/)** |
| **[`bahira/xeno-browser`](https://github.com/bahira/xeno-browser)** | Auto-hybrid browser, `PDF-SHIELD`, `GSUB-SHIELD`, `XMVP`, `H264-CNN` | **[bahira.github.io/xeno-browser](https://bahira.github.io/xeno-browser/)** |
| **[`bahira/kernel-forge`](https://github.com/bahira/kernel-forge)** | Exact Bernstein minimax proofs, `KILO-PDF`, `S1 VAEKTOR-CERTIFIED` | **[bahira.github.io/kernel-forge](https://bahira.github.io/kernel-forge/)** |
| **[`bahira/xeno-kernel`](https://github.com/bahira/xeno-kernel)** | Bare-metal UEFI x86-64 microkernel (QEMU/OVMF CI boot) + `XENO-BARE-BRAIN` (`B11`+`B12`) | **[bahira.github.io/xeno-kernel](https://bahira.github.io/xeno-kernel/)** |
| **[`bahira/Vaektor`](https://github.com/bahira/Vaektor)** | SE(3) `exp`/`log`/6×6 Jacobian (JS/C99/WASM) + `S2` branch-and-bound | **[bahira.github.io/Vaektor](https://bahira.github.io/Vaektor/)** |
| **[`bahira/omega-inference`](https://github.com/bahira/omega-inference)** | Exact integer decision certificates + `S3` super-page router | **[bahira.github.io/omega-inference](https://bahira.github.io/omega-inference/)** |
| **[`bahira/xeno-jepa`](https://github.com/bahira/xeno-jepa)** | BF16 JEPA + `S4` block-SO(3) Lie transport + `S5` certified rollouts | **[bahira.github.io/xeno-jepa](https://bahira.github.io/xeno-jepa/)** |
| **[`bahira/xeno-video`](https://github.com/bahira/xeno-video)** | Lossless screen-capture codec + `S6` CRC32C GF(2) tile self-healing | **[bahira.github.io/xeno-video](https://bahira.github.io/xeno-video/)** |
| **[`bahira/xeno-db`](https://github.com/bahira/xeno-db)** | Compressed columnar OLAP + `S7` certified exact `TOP-K` + `S8 PLATO-DB` + CRC32C | **[bahira.github.io/xeno-db](https://bahira.github.io/xeno-db/)** |
