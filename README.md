<div align="center">

# `xeno-video`

**Bit-Exact Lossless Screen-Capture Codec (`.xv v2` `I-LZ`/`P-LZ`/`I-LZT`/`P-LZT`, `XSV1 v2`, `XVL1` SSE4.2 GF(2)+MITM Self-Healing & Optional `NVENC`)**

[![CI](https://github.com/bahira/xeno-video/actions/workflows/ci.yml/badge.svg)](https://github.com/bahira/xeno-video/actions/workflows/ci.yml)
[![Shift-Left](https://github.com/bahira/xeno-video/actions/workflows/shift-left.yml/badge.svg)](https://github.com/bahira/xeno-video/actions/workflows/shift-left.yml)
[![GitHub Pages](https://img.shields.io/badge/GitHub%20Pages-Live%20Visualizer-22c55e?logo=github)](https://bahira.github.io/xeno-video/)
[![License: MIT](https://img.shields.io/badge/License-MIT-blue.svg)](LICENSE)
[![Ko-fi](https://img.shields.io/badge/Support-Ko--fi-ff5e5b?logo=ko-fi&logoColor=white)](https://ko-fi.com/bahira)

**[Live Visualizer (`bahira.github.io/xeno-video`)](https://bahira.github.io/xeno-video/)** · **[Architecture](#architecture)** · **[Verified Benchmarks](#measured-benchmarks)** · **[NVENC Side Path](#nvenc-hardware-h264-encode-optional-side-path)** · **[Build & Quickstart](#build--quickstart)** · **[Honest Limits](#honest-limits)**

</div>

---

A lossless screen-video codec (reentrant C99 core + Python player/verifier) built for desktop content: flat regions, text, repeated UI, and cursor motion. Every decoded frame is bit-exact against the source (`memcmp == 0`, `PSNR = ∞ dB`).

## Architecture

```mermaid
flowchart LR
    RGB["Raw RGB24 Frame<br/>(Desktop / UI / Swarm Capture)"] --> CTX["xv_ctx (reentrant C99 + M3 #53 guards)<br/>.xv v2: 5/6=LZ77 · 7/8=LZ77+tANS-11 · Mode 3 tANS-10"]
    RGB -.->|"optional GB10 side path"| NV["video/xeno_nvenc.{c,h}<br/>H.264 High 4:4:4 lossless / NV12"]
    CTX --> XV["Canonical .xv / .xv2 Stream<br/>0.03% synth UI · 1.57% PIL UI intra (3.76× < PNG)"]
    XV --> XVL["XVL1 Tile Seal<br/>SSE4.2 CRC32C · GF(2) 4B heal<br/>+ freestanding MITM 4-hole oracle"]
    XVL --> XSV["XSV1 v2 Container<br/>+ XVMSwarmVisualArena (XVM v5)"]
```

## Measured Benchmarks

### 1. Classic Screen Capture (v1)

- Real `demo` stream in parent project: `demo.xv -> 150 frames, 0 differences vs demo.mp4 OK`.
- Original screen capture: **`3.60%` of raw at `45 fps` encode**, vs `FFV1` `16.2%` and `utvideo` `26.6%` (~`4.5×` smaller than `FFV1`, bit-exact). Camera footage is `35.9%` (`x264rgb` wins on pans).
- Idle re-measure (2026-12-18) on committed `data/screen.mp4` (`640×480`, 90 frames, DLL rebuilt from `video/xeno_video.c`):
  - `90 trames en 1.57 s -> 57.2 fps moyenne, 9.17% du brut (encode + decode + verify)`
  - `90 trames en 0.93 s -> 96.6 fps moyenne (encode + decode, --no-verify)`
  - `90 trames en 0.91 s -> 98.8 fps moyenne (--no-verify --keyint 300)`
- Regenerated committed pair `data/screen.xv`: `90 trames, 0 differences vs screen.mp4 OK (7607719 B, types {0: 5, 4: 85})`.

*(Historical Windows MinGW gcc 15.2 / Python 3.10 / cv2 4.12 run note: `~14-22 fps` at `9.17%` of raw; earlier `24.8 fps` was measured under load.)*

### 2. S6 `XENO-VIDEO-LAZARUS` (`2026-12-21` .. `2026-12-30`)

Clean-room CRC32C GF(2) tile self-healing header ([`video/xeno_video_lazarus.h`](video/xeno_video_lazarus.h)), CI-tested with GCC `-O3 -Wall -Wextra -Werror`, strict `-fsanitize=address,undefined -fno-sanitize-recover=all`, and `-DXVL_TEST_WRAP_ALLOC` (`hot_path_heap_allocs == 0`):

- **`xvl_inspect_header()`**: streaming zero-alloc `XVL1` header parser.
- **`xvl_heal_at()`**: exact GF(2)³² recovery for `k <= 4` **distinct** known offsets (duplicate-offset guard ported from `bahira/xeno` `core/xeno_crc32c_heal.h`).
- **`xvl_mitm_4holes_scratch()`**: freestanding zero-alloc Meet-in-the-Middle recovery over 4 candidate-indexed multi-byte holes (`M <= 256` candidates/hole → up to `256⁴ = 4.29e9` combinations) using homogeneous CRC32C delta + validation oracle callback (verified at `M=64`, `16.7M` combinations, `hot_path_heap_allocs == 0`, oracle rejection leaves tile untouched).

| Operation (`64 KiB` tile) | `2026-12-21` baseline | CI `63f4770` (`ubuntu-latest`) |
| :--- | :--- | :--- |
| Seal (SSE4.2 + compile-time table) | `0.009 ms` (`6783.2 MiB/s`) | **`0.007 ms` (`9273.0 MiB/s`)** |
| Heal 4 scattered bytes | `0.290 ms` | **`0.098 ms`** (`memcmp == 0`, `PSNR = ∞`) |
| Heal 4-byte burst | `0.311 ms` | **`0.111 ms`** (`memcmp == 0`, `PSNR = ∞`) |

### 3. `.xv v2` (`I-LZ`/`P-LZ` + `I-LZT`/`P-LZT` `tANS-11`) & Swarm Visual (`2026-12-30`)

Pure ISO C99 **zero-aware 5-lane GPR-only `tANS-11`** entropy stage ([`video/xeno_tans11.h`](video/xeno_tans11.h), zero AVX2/BMI2/FPU/stdlib, exact arbitrary tail handling for any `N >= 1`, fail-closed state & length validation) adapted from `bahira/xeno` (`core/bf16/xeno_tans11_storage.c`) and `bahira/xeno-zcomp` (`xt_tans.h`) on top of LZ77 (`7=I-LZT`, `8=P-LZT`). Auto-selected by `xv_encode_frame_v2_ctx()` only when strictly smaller than Mode 3 and LZ77-only.

Same-VM A/B benchmark (`2026-12-30`, GCC 13.3 `-O3 -mavx2 -mbmi2 -mfma`, `memcmp == 0`):

| Test / Workload | v1 Mode 3 (`tANS-10`) | v2 LZ-only (`types 5/6`) | **v2 + `tANS-11` (`types 7/8`)** | Notes |
| :--- | ---: | ---: | ---: | :--- |
| `video/test_xv_v2.c` UI intra (`320×180`) | `3,719 B` (`type 0`) | `940 B` (`3.96×`) | **`357 B` (`type 7`, `10.42×`)** | Bit-exact |
| `video/test_xv_v2.c` UI P-frame (`320×180`) | `6,235 B` (`type 1`) | `942 B` (`6.62×`) | **`363 B` (`type 8`, `17.18×`)** | Bit-exact |
| `video/bench_ci.c` (`20× 640×480` UI) | — | `0.14%` (`25,935 B`), `68.33` enc / `161.11` dec MiB/s (`54.59 fps`) | **`0.03%`**, `64.62` enc / **`240.04` dec MiB/s (`57.93 fps`)** | `4.67×` smaller, `+49%` dec |
| PIL UI Dashboard intra (`640×480`, `921.6 KB`) | `80,656 B` (`8.75%`) | — | **`14,473 B` (`1.57%`)** | **`5.57× < v1`, `3.76× < PNG lvl=6` (`54,456 B`)** |
| PIL UI Dashboard 10f (`640×480`, `9.216 MB`) | `459,592 B` (`4.99%`) | — | **`58,728 B` (`0.64%`, `1 I-LZT + 9 P-LZT`)** | **`7.83× < v1`** (`PNG lvl=6` intra-only: `566,815 B`) |

*(Previous `2026-12-25` real-browser `44× 1280×720` `bench_swarm_visual.py` baseline before `I-LZT`/`P-LZT`: `.xv v2 (5/6)` `18.02%` at `51.53` enc / `139.58` dec MiB/s, `XSV1 v2` `42.81` / `103.77` MiB/s, `Anim WebP lossless` `5.04%` at `3.19` MiB/s, `PNG lvl=6` `9.03%` at `25.82` MiB/s, `Anim GIF` `4.67%` lossy `41.15 dB`; not yet re-run with Playwright/Chrome after `7/8`.)*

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
| [`video/xeno_video.c`](video/xeno_video.c) | Reentrant `xv_ctx`, v1 ABI (`0-3`), `.xv v2` (`5/6=LZ77`, `7/8=LZ77+tANS-11`), M3 `#53` header validation |
| [`video/xeno_tans11.h`](video/xeno_tans11.h) | Portable ISO C99 zero-aware 5-lane GPR-only `tANS-11` codec (exact tail, fail-closed) |
| [`video/xeno_full_suite.c`](video/xeno_full_suite.c) | Bundled Mode 3 (`tANS-10`) engine (AVX2/NEON paths, `memcpy` unaligned UB fixed) |
| [`video/xeno_video_lazarus.h`](video/xeno_video_lazarus.h) | `XVL1` SSE4.2 CRC32C, `xvl_inspect_header()`, `xvl_heal_at()`, `xvl_mitm_4holes_scratch()` |
| [`video/verify_integrity.py`](video/verify_integrity.py) | M3 `#53` decoder/plane bounds, `v1`/`v2` round-trips, and bit-flip resilience check |
| [`video/xeno_nvenc.{c,h}`](video/xeno_nvenc.c) | Optional hardware H.264 NVENC wrapper (lossless High 4:4:4 + NV12) |
| [`tests/test_nvenc_smoke.c`](tests/test_nvenc_smoke.c) | NVENC Annex-B framing & size smoke test |
| [`video/xeno_swarm_visual.py`](video/xeno_swarm_visual.py) | Thread-safe C99 wrapper (uses bundled `video/xeno_full_suite.c`), `XSV1` v1/v2, `XVMSwarmVisualArena` |
| [`video/bench_swarm_visual.py`](video/bench_swarm_visual.py) | 44-frame real browser benchmark suite |
| [`tests/test_swarm_visual.py`](tests/test_swarm_visual.py) | `XSV1`, Lazarus heal, preview & arena unit tests (`stdlib` + `Pillow`) |
| [`video/player.py`](video/player.py) / [`video/verify_demo.py`](video/verify_demo.py) | Reference decoder/player (handles type `4`) & frame-by-frame verifier |
| [`video/bench_ci.c`](video/bench_ci.c), [`video/test_xv_v2.c`](video/test_xv_v2.c), [`video/test_lazarus_hardening.c`](video/test_lazarus_hardening.c) | CI benchmark, v2/`tANS-11`/M3 tests, and zero-alloc Lazarus + MITM-4H hardening |

## Build & Quickstart

```bash
# Pure-C99 v2 + tANS-11 + M3 guards (bundled video/xeno_full_suite.c)
gcc -std=gnu99 -O3 -mavx2 -mbmi2 -mfma -Wall -Wextra -Werror \
    -Wno-unused-function -Wno-array-bounds -I video video/test_xv_v2.c -lm -o /tmp/test_xv_v2
/tmp/test_xv_v2

# Lazarus S6 + MITM-4H zero-alloc hardening
gcc -std=c99 -O3 -Wall -Wextra -Werror -DXVL_TEST_WRAP_ALLOC \
    -Wl,--wrap=malloc -Wl,--wrap=calloc -Wl,--wrap=realloc \
    video/test_lazarus_hardening.c -o /tmp/test_lazarus_hardening
/tmp/test_lazarus_hardening

# M3 integrity & Swarm Visual tests (Swarm Visual requires Pillow; verify_demo needs numpy + OpenCV)
python3 video/verify_integrity.py
python3 -m unittest tests/test_swarm_visual.py -v
python3 video/verify_demo.py data/screen.xv data/screen.mp4
```

`--no-verify` skips per-frame control decode (exactness covered by roundtrip tests); `--realtime` drops source frames to keep target wall-clock fps.

## Honest Limits

- Screen content is the target. On camera footage the ratio is much worse (`35.9%`; `x264rgb` wins on pans).
- Real-browser `44× 1280×720` Playwright benchmark (`video/bench_swarm_visual.py`) has not yet been re-run after adding `I-LZT`/`P-LZT` (`types 7/8`); `I-LZT`/`P-LZT` wins are verified on `test_xv_v2.c`, `bench_ci.c`, and PIL UI dashboards (`640×480`).
- `XVL1` GF(2) recovery (`xvl_heal_at`) requires known distinct byte offsets and caps unique recovery at `k <= 4` bytes per 32-bit CRC32C header (rank-deficient subsets return `-1`). `xvl_mitm_4holes_scratch` requires 4 non-overlapping candidate sets (`M <= 256` each) plus a caller-supplied scratch buffer and oracle callback.
- The committed `data/screen.mp4` compresses to `9.17%` of raw (legacy v1 `types {0:5, 4:85}`), not the `3.60%` of the original unbundled screen capture.
- `video/xeno_swarm_visual.py` and `tests/test_swarm_visual.py` require `Pillow` (`PIL`); the `xl-c99` eviction backend is optional and only loads when the sibling `../xeno-lang` repo is present.
- `video/xeno_full_suite.c` still guards x86 AVX2 paths with `#if defined(__x86_64__)` rather than `&& defined(__AVX2__)`, so x86 builds currently require `-mavx2 -mbmi2 -mfma`.
- `tans10_compress`/`tans10_decompress` in `video/xeno_full_suite.c` assume `N % 8 == 0` (always padded by `mode3_rgb2d`); `video/xeno_tans11.h` handles arbitrary `N >= 1`.
- The player is a reference decoder, not a real-time player.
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
| **[`bahira/Vaektor`](https://github.com/bahira/Vaektor)** | SE(3) `exp`/`log`/6×6 Jacobian (`MIT`) | **[bahira.github.io/Vaektor](https://bahira.github.io/Vaektor/)** |
| **[`bahira/omega-inference`](https://github.com/bahira/omega-inference)** | Exact integer decision certs + `S3` router (`Apache-2.0`) | **[bahira.github.io/omega-inference](https://bahira.github.io/omega-inference/)** |
| **[`bahira/xeno-jepa`](https://github.com/bahira/xeno-jepa)** | BF16 JEPA + `S4` block-SO(3) + `S5` certified rollouts | **[bahira.github.io/xeno-jepa](https://bahira.github.io/xeno-jepa/)** |
| **[`bahira/xeno-video`](https://github.com/bahira/xeno-video)** | `.xv v2` (`I-LZ`/`P-LZ`), `XSV1 v2`, `S6` GF(2) self-healing | **[bahira.github.io/xeno-video](https://bahira.github.io/xeno-video/)** |
| **[`bahira/xeno-db`](https://github.com/bahira/xeno-db)** | Columnar OLAP + `S7` exact `TOP-K` + `S8 PLATO-DB` | **[bahira.github.io/xeno-db](https://bahira.github.io/xeno-db/)** |
| **[`bahira/superspear`](https://github.com/bahira/superspear)** | Symbolic regression (`143` kernels / `90` fast slots) + PULSE v2 | **[bahira.github.io/superspear](https://bahira.github.io/superspear/)** |
| **[`bahira/experiments`](https://github.com/bahira/experiments)** | Open lab & Paper 1 track (`TMLR`/`ICML 2027`) | **[bahira.github.io/experiments](https://bahira.github.io/experiments/)** |
| **[`bahira/xeno-showcase`](https://github.com/bahira/xeno-showcase)** | Public showcase — every claim with raw command/stdout | **[bahira.github.io/xeno-showcase](https://bahira.github.io/xeno-showcase/)** |
| **[`bahira/xeno-audit-cli`](https://github.com/bahira/xeno-audit-cli)** | Readiness audit & receipt-grounding hard-veto CLI | **[bahira.github.io/xeno-audit-cli](https://bahira.github.io/xeno-audit-cli/)** |
| **[`bahira/xeno-arch`](https://github.com/bahira/xeno-arch)** | `XIB-v4` breakthroughs B1–B9 (`MIT`) | **[bahira.github.io/xeno-arch](https://bahira.github.io/xeno-arch/)** |
| **[`bahira/xeno-olap-wasm`](https://github.com/bahira/xeno-olap-wasm)** | Browser-native compressed columnar OLAP WASM | **[bahira.github.io/xeno-olap-wasm](https://bahira.github.io/xeno-olap-wasm/)** |
| **[`bahira/xpv4-quantum-d128`](https://github.com/bahira/xpv4-quantum-d128)** | Exact Pauli-Z ground state & Gibbs (`MIT`) | **[bahira.github.io/xpv4-quantum-d128](https://bahira.github.io/xpv4-quantum-d128/)** |
