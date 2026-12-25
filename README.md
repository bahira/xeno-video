<div align="center">

# `xeno-video`

**Bit-Exact Lossless Screen-Capture Codec (`.xv v2` `I-LZ`/`P-LZ`, `XSV1 v2`, `XVL1` SSE4.2 GF(2) Self-Healing & Optional `NVENC`)**

[![CI](https://github.com/bahira/xeno-video/actions/workflows/ci.yml/badge.svg)](https://github.com/bahira/xeno-video/actions/workflows/ci.yml)
[![Shift-Left](https://github.com/bahira/xeno-video/actions/workflows/shift-left.yml/badge.svg)](https://github.com/bahira/xeno-video/actions/workflows/shift-left.yml)
[![GitHub Pages](https://img.shields.io/badge/GitHub%20Pages-Live%20Visualizer-22c55e?logo=github)](https://bahira.github.io/xeno-video/)
[![License: MIT](https://img.shields.io/badge/License-MIT-blue.svg)](LICENSE)
[![Ko-fi](https://img.shields.io/badge/Support-Ko--fi-ff5e5b?logo=ko-fi&logoColor=white)](https://ko-fi.com/bahira)

**[Live Visualizer (`bahira.github.io/xeno-video`)](https://bahira.github.io/xeno-video/)** · **[Architecture](#architecture)** · **[Verified Benchmarks](#measured-benchmarks)** · **[NVENC Side Path](#nvenc-hardware-h264-encode-optional-side-path)** · **[Build & Quickstart](#build--quickstart)** · **[Honest Limits](#honest-limits)**

</div>

---

A lossless screen-video codec (reentrant C99 core + zero-dependency Python player/verifier) built for desktop content: flat regions, text, repeated UI, and cursor motion. Every decoded frame is bit-exact against the source (`memcmp == 0`, `PSNR = ∞ dB`).

## Architecture

```mermaid
flowchart LR
    RGB["Raw RGB24 Frame<br/>(Desktop / UI / Swarm Capture)"] --> CTX["xv_ctx (reentrant C99)<br/>.xv v2: 5=I-LZ · 6=P-LZ · Mode 3 tANS"]
    RGB -.->|"optional GB10 side path"| NV["video/xeno_nvenc.{c,h}<br/>H.264 High 4:4:4 lossless / NV12"]
    CTX --> XV["Canonical .xv / .xv2 Stream<br/>51.53 MiB/s enc · 139.58 MiB/s dec"]
    XV --> XVL["XVL1 Tile Seal<br/>SSE4.2 CRC32C (6,783.2 MiB/s)<br/>GF(2) 4-byte heal · PSNR = ∞"]
    XVL --> XSV["XSV1 v2 Container<br/>+ XVMSwarmVisualArena (XVM v5)"]
```

## Measured Benchmarks

### 1. Classic Screen Capture (v1)

- Real `demo` stream in parent project: `demo.xv -> 150 frames, 0 differences vs demo.mp4 OK`.
- Original screen capture: **`3.60%` of raw at `45 fps` encode**, vs `FFV1` `16.2%` and `utvideo` `26.6%` (~`4.5×` smaller than `FFV1`, bit-exact). Camera footage is `35.9%` (`x264rgb` wins on pans).
- Idle re-measure (2026-12-18) on committed `data/screen.mp4` (`640×480`, 90 frames, DLL rebuilt from `xeno_video.c`):
  - `90 trames en 1.57 s -> 57.2 fps moyenne, 9.17% du brut (encode + decode + verify)`
  - `90 trames en 0.93 s -> 96.6 fps moyenne (encode + decode, --no-verify)`
  - `90 trames en 0.91 s -> 98.8 fps moyenne (--no-verify --keyint 300)`
- Regenerated committed pair `data/screen.xv`: `90 trames, 0 differences vs screen.mp4 OK (7607719 B, types {0: 5, 4: 85})`.

*(Historical Windows MinGW gcc 15.2 / Python 3.10 / cv2 4.12 run note: `~14-22 fps` at `9.17%` of raw; earlier `24.8 fps` was measured under load.)*

### 2. S6 `XENO-VIDEO-LAZARUS` (`2026-12-21`)

Clean-room CRC32C GF(2) tile self-healing header (`video/xeno_video_lazarus.h`, CI-tested with GCC `-O3 -Wall -Wextra -Werror` and `-fsanitize=address,undefined`):

| Operation (`64 KiB` tile) | Measured | Notes |
| :--- | :--- | :--- |
| Seal (SSE4.2 + compile-time table) | **`0.009 ms` (`6783.2 MiB/s`)** | ~`100×` faster than `0.926–1.229 ms` baseline |
| Heal 4 scattered bytes | **`0.290 ms`** (`ASan/UBSan`: `0.804 ms`) | `memcmp == 0`, **`PSNR = ∞ dB`** (down from `2.460–3.915 ms`) |
| Heal 4-byte burst | **`0.311 ms`** (`ASan/UBSan`: `0.911 ms`) | `memcmp == 0`, **`PSNR = ∞ dB`** (down from `2.009–2.514 ms`) |

### 3. Swarm Visual Context Protocol (`.xv v2` + `.xsv1` + `XVM v5`/`v3`, `2026-12-25`)

Zero-NumPy/zero-OpenCV multi-agent visual context tooling plus reentrant `.xv v2` (`xv_ctx` + pure-C99 SubGreen/MED/LZ77 frame types `5=I-LZ` / `6=P-LZ`, zero external deps; `tests/test_swarm_visual.py` **`4/4 PASS`**, `evict_backend == "xl-c99"`).

Synthetic UI test (`video/test_xv_v2.c`, `-O3` + ASan/UBSan): `I-LZ` **`3.96×` smaller** (`3719 → 940 B`), `P-LZ` **`6.62×` smaller** (`6235 → 942 B`).

Real browser benchmark (`video/bench_swarm_visual.py`, `44` real `1280×720` frames, `116.02 MiB` raw, `2026-12-25T09:37:05Z`):

| Codec / Container | Enc MiB/s | Dec MiB/s | Size (% raw) | Exactness |
| :--- | ---: | ---: | ---: | :--- |
| **`XENO .xv v2 (LZ+tANS)`** | **`51.53`** | **`139.58`** | `21,918,829 B` (**`18.02%`**, `5.55×`) | `PSNR = inf` (`1.57×` smaller on `studio_hub`: `7.31%` vs `11.46%` v1) |
| **`XSV1 v2 (.xv2 + XVL1)`** | **`42.81`** (`+73.5%` vs v1) | **`103.77`** (`+74.7%` vs v1) | `21,919,581 B` (**`18.02%`**) | `exact=True` (v1 was `24.67` / `59.40 MiB/s`) |
| `Anim WebP (lossless)` | `3.19` | — | **`5.04%`** | `exact=True`, `PSNR = inf` (`.xv v2` is `16.2×` faster encode) |
| `PNG lvl=6` | `25.82` | — | `9.03%` | `exact=True` (`.xv v2` is `2.0×` faster encode) |
| `Anim GIF` | — | — | `4.67%` | **Lossy**: alters `12.94%` of pixels (`41.15 dB`, preview-only) |

## NVENC Hardware H.264 Encode (Optional Side Path)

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

## Contents

| File | Role |
| :--- | :--- |
| `xeno_video.c` | Legacy v1 codec (frames, motion, tANS) |
| `video/xeno_video.c` | Reentrant `xv_ctx` + `.xv v2` (`5=I-LZ` / `6=P-LZ`, ABI-compatible with v1) |
| `video/xeno_video_lazarus.h` | `XVL1` SSE4.2 CRC32C + `O(1)` 512-slot blind-1B + GF(2) 4-byte heal |
| `video/xeno_nvenc.{c,h}` | Optional hardware H.264 NVENC wrapper (lossless High 4:4:4 + NV12) |
| `tests/test_nvenc_smoke.c` | NVENC Annex-B framing & size smoke test |
| `video/xeno_swarm_visual.py` | Thread-safe C99 wrapper, `XSV1` v1/v2, `XVMSwarmVisualArena`, preview helper |
| `video/bench_swarm_visual.py` | 44-frame real browser benchmark suite |
| `player.py` / `verify_demo.py` | Reference decoder/player & frame-by-frame verifier |
| `bench_codec.py`, `bench_rivals.py` | Ratio and speed benchmarks |
| `make_*.py` | Synthetic clip generators |

## Build & Quickstart

```bash
# Legacy v1 DLL (requires ../xeno/tests/xeno_full_suite.c on include path)
gcc -O3 -mavx2 -mbmi2 -mfma -shared xeno_video.c -I ../xeno/tests -o xeno_video.dll -lm
python verify_demo.py demo.xv demo.mp4   # requires Python 3 + numpy + OpenCV

# Pure-C99 v2 + Swarm Visual tests (zero external deps)
python3 -m unittest tests/test_swarm_visual.py -v
```

`--no-verify` skips per-frame control decode (exactness covered by roundtrip tests); `--realtime` drops source frames to keep target wall-clock fps.

## Honest Limits

- Screen content is the target. On camera footage the ratio is much worse (`35.9%`; `x264rgb` wins on pans).
- On anti-aliased text frames, pure-C99 LZ77 without a final entropy stage falls back to Mode 3 `tANS`, keeping `WebP lossless`/`PNG` smaller on text-heavy dashboards.
- `XVL1` GF(2) recovery requires known erased/corrupted byte offsets and caps unique recovery at `k <= 4` bytes per 32-bit CRC32C header (rank-deficient random 4-offset subsets honestly return `-1`).
- The committed `data/screen.mp4` compresses to `9.17%` of raw, not the `3.60%` of the original unbundled screen capture.
- Legacy `xeno_video.c` header comment still lists frame types `0-3` while `player.py` handles frame type `4` (85/90 frames in `data/screen.xv`).
- The player is a reference decoder, not a real-time player.
- Legacy v1 `xeno_video.c` requires `xeno_full_suite.c` from `../xeno/tests` (not bundled here).
- NVENC side path (`video/xeno_nvenc.{c,h}`): requires `ffnvcodec_nvEncodeAPI.h` n12.0.16.0 (API 12.0), rejects `< 160×120` in lossless 4:4:4 mode, and ships no H.264 decoder (framing/size smoke test only).

## XENO 20-Site Ecosystem Observatory

| Repository | Layer | Live GitHub Pages |
| :--- | :--- | :--- |
| **[`bahira/bahira.github.io`](https://github.com/bahira/bahira.github.io)** | Central Silicon Studio Hub (14 zero-import WASMs) | **[bahira.github.io](https://bahira.github.io/)** |
| **[`bahira/xeno`](https://github.com/bahira/xeno)** | Lossless `BF16`, `DS41-Fast`, `SimpleLoop` `LoopKV`, CUDA | **[bahira.github.io/xeno](https://bahira.github.io/xeno/)** |
| **[`bahira/xeno-lang`](https://github.com/bahira/xeno-lang)** | `XL v1.6.0` (`@packed`, `@warp_reduce`, `@kulisch`, `--cuda-graph`, `wasm32`) | **[bahira.github.io/xeno-lang](https://bahira.github.io/xeno-lang/)** |
| **[`bahira/xeno-osfs`](https://github.com/bahira/xeno-osfs)** | Transparent VFS (`LD_PRELOAD` / Win32 IAT) & `XVM v1`–`v6` | **[bahira.github.io/xeno-osfs](https://bahira.github.io/xeno-osfs/)** |
| **[`bahira/SpearVM`](https://github.com/bahira/SpearVM)** | CPU SIMD math, `SPUR-TERNLOG` W^X JIT, DFlash2 & LFlash | **[bahira.github.io/SpearVM](https://bahira.github.io/SpearVM/)** |
| **[`bahira/xeno-browser`](https://github.com/bahira/xeno-browser)** | Auto-hybrid browser, `PDF-SHIELD`, `GSUB-SHIELD`, `XMVP` | **[bahira.github.io/xeno-browser](https://bahira.github.io/xeno-browser/)** |
| **[`bahira/kernel-forge`](https://github.com/bahira/kernel-forge)** | Exact Bernstein minimax proofs, `KILO-PDF`, `S1` | **[bahira.github.io/kernel-forge](https://bahira.github.io/kernel-forge/)** |
| **[`bahira/xeno-kernel`](https://github.com/bahira/xeno-kernel)** | Bare-metal UEFI x86-64 microkernel (QEMU/OVMF) | **[bahira.github.io/xeno-kernel](https://bahira.github.io/xeno-kernel/)** |
| **[`bahira/Vaektor`](https://github.com/bahira/Vaektor)** | SE(3) `exp`/`log`/6×6 Jacobian (`AGPL-3.0-only`) | **[bahira.github.io/Vaektor](https://bahira.github.io/Vaektor/)** |
| **[`bahira/omega-inference`](https://github.com/bahira/omega-inference)** | Exact integer decision certs + `S3` router (`Apache-2.0`) | **[bahira.github.io/omega-inference](https://bahira.github.io/omega-inference/)** |
| **[`bahira/xeno-jepa`](https://github.com/bahira/xeno-jepa)** | BF16 JEPA + `S4` block-SO(3) + `S5` certified rollouts | **[bahira.github.io/xeno-jepa](https://bahira.github.io/xeno-jepa/)** |
| **[`bahira/xeno-video`](https://github.com/bahira/xeno-video)** | `.xv v2` (`I-LZ`/`P-LZ`), `XSV1 v2`, `S6` GF(2) self-healing | **[bahira.github.io/xeno-video](https://bahira.github.io/xeno-video/)** |
| **[`bahira/xeno-db`](https://github.com/bahira/xeno-db)** | Columnar OLAP + `S7` exact `TOP-K` + `S8 PLATO-DB` | **[bahira.github.io/xeno-db](https://bahira.github.io/xeno-db/)** |
| **[`bahira/superspear`](https://github.com/bahira/superspear)** | Symbolic regression (`143` kernels / `90` fast slots) + PULSE v2 | **[bahira.github.io/superspear](https://bahira.github.io/superspear/)** |
| **[`bahira/experiments`](https://github.com/bahira/experiments)** | Open lab & Paper 1 track (`TMLR`/`ICML 2027`) | **[bahira.github.io/experiments](https://bahira.github.io/experiments/)** |
| **[`bahira/xeno-showcase`](https://github.com/bahira/xeno-showcase)** | Public showcase — every claim with raw command/stdout | **[bahira.github.io/xeno-showcase](https://bahira.github.io/xeno-showcase/)** |
| **[`bahira/xeno-audit-cli`](https://github.com/bahira/xeno-audit-cli)** | Readiness audit & receipt-grounding hard-veto CLI | **[bahira.github.io/xeno-audit-cli](https://bahira.github.io/xeno-audit-cli/)** |
| **[`bahira/xeno-arch`](https://github.com/bahira/xeno-arch)** | `XIB-v4` breakthroughs B1–B9 (`AGPL-3.0-only`) | **[bahira.github.io/xeno-arch](https://bahira.github.io/xeno-arch/)** |
| **[`bahira/xeno-olap-wasm`](https://github.com/bahira/xeno-olap-wasm)** | Browser-native compressed columnar OLAP WASM | **[bahira.github.io/xeno-olap-wasm](https://bahira.github.io/xeno-olap-wasm/)** |
| **[`bahira/xpv4-quantum-d128`](https://github.com/bahira/xpv4-quantum-d128)** | Exact Pauli-Z ground state & Gibbs (`AGPL-3.0-only`) | **[bahira.github.io/xpv4-quantum-d128](https://bahira.github.io/xpv4-quantum-d128/)** |
