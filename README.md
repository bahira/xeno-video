<div align="center">

# `xeno-video`

**Bit-Exact Lossless Screen-Capture Codec (`.xv v2` `I-LZ`/`P-LZ`/`I-LZT`/`P-LZT`/`P-SCRL`, `XSV1 v2`, `XVL1` SSE4.2 GF(2)+MITM Self-Healing & Optional `NVENC`)**

[![CI](https://github.com/bahira/xeno-video/actions/workflows/ci.yml/badge.svg)](https://github.com/bahira/xeno-video/actions/workflows/ci.yml)
[![Shift-Left](https://github.com/bahira/xeno-video/actions/workflows/shift-left.yml/badge.svg)](https://github.com/bahira/xeno-video/actions/workflows/shift-left.yml)
[![GitHub Pages](https://img.shields.io/badge/GitHub%20Pages-Live%20Visualizer-22c55e?logo=github)](https://bahira.github.io/xeno-video/)
[![Open In Colab](https://colab.research.google.com/assets/colab-badge.svg)](https://colab.research.google.com/github/bahira/xeno-video/blob/main/notebooks/xeno_video_t4_colab.ipynb)
[![License: MIT](https://img.shields.io/badge/License-MIT-blue.svg)](LICENSE)
[![Ko-fi](https://img.shields.io/badge/Support-Ko--fi-ff5e5b?logo=ko-fi&logoColor=white)](https://ko-fi.com/bahira)

**[Live Visualizer (`bahira.github.io/xeno-video`)](https://bahira.github.io/xeno-video/)** · **[Architecture](#architecture)** · **[Verified Benchmarks](#measured-benchmarks)** · **[NVENC Side Path](#nvenc-hardware-h264-encode-optional-side-path)** · **[Build & Quickstart](#build--quickstart)** · **[Honest Limits](#honest-limits)**

</div>

---

A lossless screen-video codec (reentrant C99 core + Python player/verifier) built for desktop content: flat regions, text, repeated UI, and cursor motion. Every decoded frame is bit-exact against the source (`memcmp == 0`, `PSNR = ∞ dB`).

## Architecture

```mermaid
flowchart LR
    RGB["Raw RGB24 Frame<br/>(Desktop / UI / Swarm Capture)"] --> CTX["xv_ctx (reentrant C99 + M3 #53 guards)<br/>.xv v2: 5/6=LZ77 · 7/8=LZ77+tANS-11 · 9=P-SCRL · Mode 3"]
    RGB -.->|"optional GB10 side path"| NV["video/xeno_nvenc.{c,h}<br/>H.264 High 4:4:4 lossless / NV12"]
    CTX --> XV["Canonical .xv / .xv2 Stream<br/>0.03% synth UI · 0.81% scrolling term · 0.83% Pulse v2"]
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

### 3. `.xv v2` (`I-LZ`/`P-LZ`, `I-LZT`/`P-LZT` `tANS-11` & `P-SCRL` 1D Scroll) & Swarm Visual (`2026-12-30`)

Pure ISO C99 **zero-aware 5-lane GPR-only `tANS-11`** entropy stage ([`video/xeno_tans11.h`](video/xeno_tans11.h), zero AVX2/BMI2/FPU/stdlib, exact arbitrary tail handling for any `N >= 1`, fail-closed state & length validation) adapted from `bahira/xeno` (`core/bf16/xeno_tans11_storage.c`) and `bahira/xeno-zcomp` (`xt_tans.h`) on top of LZ77 (`7=I-LZT`, `8=P-LZT`). `xv_encode_frame_v2_ctx()` adds **1D vertical scroll prediction (`9=P-SCRL`)** when standard `P` exceeds `raw / 64` (FNV-1a row fingerprints + exact `memcmp` majority vote over `dy = sy - y`, row-shifted delta + `SubGreen+MED+LZ77+tANS-11`, strict `0 < |dy| < h` decode checks), and skips the expensive Mode 3 `tANS-10` pass when the packet is already `<= raw / 32` (`3.125%`).

Same-VM `video/bench_ci.c` (`20× 640×480` UI, GCC 13.3 `-O3 -mavx2 -mbmi2 -mfma`, `memcmp == 0`):
- Before (`63f4770` LZ-only): `0.14%` (`25,935 B`), `68.33` enc / `161.11` dec MiB/s (`54.59 fps`)
- `I-LZT`/`P-LZT` (no fast-path): `0.03%`, `64.62` enc / `240.04` dec MiB/s (`57.93 fps`)
- `I-LZT`/`P-LZT` + fast-path: `0.03%` (`4.67×` smaller), `237.54` enc / `249.95` dec MiB/s (`138.57 fps`)
- **`I-LZT`/`P-LZT`/`P-SCRL` + fast-path**: **`0.03%`**, **`285.94` enc / `253.43` dec MiB/s (`152.86 fps`, zero regression)**

Reproducible 6-workload suite ([`video/bench_ui_suite.py`](video/bench_ui_suite.py) → [`docs/receipts/codec_bench_receipt.json`](docs/receipts/codec_bench_receipt.json), `640×480` RGB24, SHA-256 verified; `PNG`/`WebP` are intra-only baselines):

| Workload | `v1` Mode 3 | **`v2` (`7/8/9`)** | `v2` Enc ms | `PNG lvl=6` | `WebP lossless` |
| :--- | ---: | ---: | ---: | ---: | ---: |
| `flat_ui_10f` | `0.07%` | **`0.02%`** (`3.01× < v1`) | **`79.92 ms`** | `0.22%` (`104.22 ms`) | `0.01%` (`117.91 ms`) |
| `dashboard_10f` | `4.84%` | **`0.62%`** (`7.85× < v1`) | **`58.18 ms`** | `5.66%` (`186.55 ms`) | `0.34%` (`310.67 ms`) |
| `dashboard_intra` | `9.70%` | **`1.60%`** (`6.05× < v1`) | **`4.45 ms`** | `5.41%` (`17.80 ms`) | `0.33%` (`32.14 ms`) |
| `terminal_10f` | `12.35%` | **`0.81%`** (`15.33× < v1`, `P-SCRL:9`) | **`122.99 ms`** | `2.53%` (`161.45 ms`) | **`0.72%`** (`238.60 ms`) |
| `gradient_1f` | `4.37%` | `0.36%` (`11.98× < v1`) | **`4.00 ms`** | `0.22%` (`16.05 ms`) | `0.15%` (`115.67 ms`) |
| `noise_1f` | `100.00%` | `100.00%` (`raw`) | **`35.87 ms`** | `100.20%` (`61.57 ms`) | `100.01%` (`91.83 ms`) |

`video/test_xv_v2.c` (`320×180`): UI intra `3,719 → 357 B` (`10.42×`), UI P-frame `6,235 → 363 B` (`17.18×`), `P-SCRL` scroll up `145,926 → 81 B` (`1,801.56×`), scroll down `98 B`.

**Real-browser `44× 1280×720` (`116.02 MiB` raw, Playwright + Chrome `158.0.8127.36`, `errors: []`, standalone HTML fetched from `bahira/*`, `2026-12-30`):**

| Pipeline | Ratio (% raw) | Enc MiB/s | Dec MiB/s | Exact |
| :--- | ---: | ---: | ---: | :---: |
| `.xv (std)` v1 | `13.78%` | `84.64` | `157.90` | `∞ dB` |
| **`.xv v2` (`7/8/9`)** | **`8.97%`** (`11.14×`, `2.01× <` prior `5/6`) | `37.87` | `87.46` | `∞ dB` |
| **`XSV1 v2` (`.xv2 + XVL1`)** | **`8.97%`** | **`52.46`** | `123.54` | `∞ dB` |
| `PNG (lvl=6, frame)` | `7.82%` | `28.82` | `165.18` | `∞ dB` |
| `WebP lossless (frame)` | `5.65%` | `3.51` | `210.56` | `∞ dB` |
| `Anim WebP (lossless)` | `3.66%` | `4.88` | `252.39` | `∞ dB` |
| `Anim GIF (256c)` | `3.19%` | `19.26` | `347.15` | `40.64 dB` (lossy) |

- Per-workload highlight (`superspear_pulse_v2`, 12f): **`.xv v2` / `XSV1 v2` hit `0.83%`** (`I-LZT:1, P-SCRL:4, skip:7`, `XSV1 v2` `91.05` enc / `173.70` dec MiB/s) — **smaller than `Anim WebP lossless` (`0.93%`), `Anim GIF` lossy (`1.17%`), `WebP` (`2.02%`), `PNG lvl=6` (`4.53%`), and `.xv v1` (`7.29%`)**.
- `xvm_v5_sweep` (`python-fallback`, 2/4/8 MiB caps): `44/44` SHA-256 OK, `0` pinned evictions; `xvm_v3_lazy_vfs` skipped (optional sibling `xeno-osfs` not cloned).
- Prior `2026-12-25` real-browser baseline before `7/8/9`: `.xv v2 (5/6)` `18.02%`.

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
| [`Makefile`](Makefile) | Out-of-tree build (`BUILD_DIR=/tmp/xeno-video-build`): `lib`, `cli`, `test`, `asan`, `portable`, `fuzz`, `bench`, `wasm`, `verify-py` |
| [`video/xeno_video.h`](video/xeno_video.h) | Public C API header (v1 ABI + reentrant `xv_ctx` v2 API) |
| [`video/xeno_video.c`](video/xeno_video.c) | Reentrant `xv_ctx`, v1 ABI (`0-3`), `.xv v2` (`5/6=LZ77`, `7/8=LZ77+tANS-11`, `9=P-SCRL` + fast-path), M3 `#53` guards |
| [`video/xeno_tans11.h`](video/xeno_tans11.h) | Portable ISO C99 zero-aware 5-lane GPR-only `tANS-11` codec (exact tail, fail-closed) |
| [`video/xeno_xv2_container.h`](video/xeno_xv2_container.h) | Canonical `.xv2` container: CRC32C header, `XVL1` records, `IDX1`/`XVE2` `O(log K)` seek index |
| [`video/xeno_video_cli.c`](video/xeno_video_cli.c) | Zero-dep C CLI: `info`, `verify`, `encode` (file or `-` stdin), `decode`, `seek` (`O(log K)` `IDX1`), `diff`, `heal`, `selftest` |
| [`video/xeno_wasm_decoder.c`](video/xeno_wasm_decoder.c) / [`tests/test_wasm_decoder.mjs`](tests/test_wasm_decoder.mjs) | Pure freestanding zero-import `wasm32` decoder (`types 2,3,5-9`) + `XVL1` GF(2) 4B healer (`10,050 B`, 0 libc/WASI) |
| [`video/xeno_playwright_recorder.py`](video/xeno_playwright_recorder.py) / [`tests/test_playwright_recorder.py`](tests/test_playwright_recorder.py) | Playwright E2E/agent `XSV1 v2` recorder, `--arena-mib` RAM cap, bit-exact `compare` + diff PNG heatmap |
| [`video/term_to_xv2.py`](video/term_to_xv2.py) | Scrolling terminal/CI log → RGB24 → `.xv2` (`stdin` pipe) or `.xsv1` (`git log`: `0.62%–0.65%` raw, `6.43× < PNG`) |
| [`video/xeno_dataset.py`](video/xeno_dataset.py) / [`tests/test_xeno_dataset.py`](tests/test_xeno_dataset.py) | Zero-dep `.xv2` ML dataset loader: `IDX1` random-access, zero-decode `skip`/`P-SCRL dy` scan, ViT-16 patch mask, JSONL manifest, optional NumPy/PyTorch adapters |
| [`notebooks/xeno_video_t4_colab.ipynb`](notebooks/xeno_video_t4_colab.ipynb) | Ready-to-run Google Colab T4 lab: native build, `term_to_xv2`, GF(2) 3B heal, `IDX1` `seek`, ViT-16 mask, PyTorch FP16 AMP `DataLoader` training |
| [`video/xeno_full_suite.c`](video/xeno_full_suite.c) | Bundled Mode 3 (`tANS-10`) engine (AVX2/BMI2, NEON & portable `-mno-avx2`, UBSan-clean, Clang-clean) |
| [`video/xeno_video_lazarus.h`](video/xeno_video_lazarus.h) | `XVL1` SSE4.2 CRC32C, `xvl_inspect_header()`, `xvl_heal_at()`, `xvl_mitm_4holes_scratch()` |
| [`tests/test_fuzz_corpus.c`](tests/test_fuzz_corpus.c) | 2,000-iteration deterministic fuzz harness across 5 parsers (`ASan`/`UBSan`) |
| [`tests/test_xv01_compat.py`](tests/test_xv01_compat.py) | Pure-stdlib backward-compat test decoding all 90 frames of `data/screen.xv` (`{0:5, 4:85}`) |
| [`video/verify_integrity.py`](video/verify_integrity.py) | M3 `#53` decoder/plane bounds, `v1`/`v2` round-trips, and bit-flip resilience check |
| [`video/bench_ui_suite.py`](video/bench_ui_suite.py) | 6-workload UI bench (`v1`, `v2`, `PNG lvl=6`, `WebP lossless`) → SHA-256 JSON receipt |
| [`video/xeno_nvenc.{c,h}`](video/xeno_nvenc.c) / [`tests/test_nvenc_smoke.c`](tests/test_nvenc_smoke.c) | Optional hardware H.264 NVENC wrapper + Annex-B smoke test |
| [`video/xeno_swarm_visual.py`](video/xeno_swarm_visual.py) / [`tests/test_swarm_visual.py`](tests/test_swarm_visual.py) | Thread-safe C99 wrapper, `XSV1` v1/v2, `XVMSwarmVisualArena` (`stdlib` + `Pillow`) |
| [`video/player.py`](video/player.py) / [`video/verify_demo.py`](video/verify_demo.py) | Legacy Windows player (handles type `4`) & OpenCV frame verifier |
| [`CHANGELOG.md`](CHANGELOG.md) / [`SECURITY.md`](SECURITY.md) | Release notes (`v1.0.0`, `v2.0.0`, `v2.1.0`, `Unreleased`) & threat model |

## Build & Quickstart

```bash
make test asan portable fuzz bench wasm verify-py
python3 video/bench_ui_suite.py --out docs/receipts/codec_bench_receipt.json

# Standalone .xv2 CLI (streaming stdin, O(log K) seek, bit-exact diff, 4B heal)
make cli
/tmp/xeno-video-build/xeno_video_cli selftest
git log -n 80 --stat | python3 video/term_to_xv2.py /tmp/log.xv2 --compare-png
/tmp/xeno-video-build/xeno_video_cli seek /tmp/log.xv2 10 /tmp/frame10.rgb

# ML dataset scan / manifest / sparse ViT-16 patch bench (optional PyTorch via ds.to_torch_dataset())
python3 video/xeno_dataset.py scan /tmp/log.xv2
python3 video/xeno_dataset.py bench /tmp/log.xv2 --patch-size 16
python3 video/xeno_dataset.py manifest /tmp/log.xv2 /tmp/manifest.jsonl --patches

# Playwright E2E / agent visual recording & golden-master regression gate
python3 video/xeno_playwright_recorder.py record https://example.com /tmp/run.xsv1 --arena-mib 4
python3 video/xeno_playwright_recorder.py compare /tmp/golden.xsv1 /tmp/run.xsv1 --diff-png /tmp/diff.png

# Pure freestanding zero-import wasm32 decoder + GF(2) healer (requires clang + lld + node)
make wasm
```

`--no-verify` skips per-frame control decode (exactness covered by roundtrip tests); `--realtime` drops source frames to keep target wall-clock fps.

## Honest Limits

- Screen content is the target. On camera footage the ratio is much worse (`35.9%`; `x264rgb` wins on pans).
- On `terminal_10f`, `P-SCRL` (`0.81%`) trails intra-only `WebP lossless` (`0.72%`) by `0.09 pt` while beating `PNG lvl=6` (`2.53%`) by `3.12×`. Across the 6-workload suite, `WebP lossless` is smaller on all 5 compressible workloads (`v2` is 75 B smaller on `noise_1f`) while `xeno-video` trades ratio for `1.48×–28.9×` faster CPU encode.
- Real-browser Chrome `158.0.8127.36` benchmark (`44× 1280×720`, standalone HTML fetched from `bahira/*`, `errors: []`): aggregate `.xv v2` `8.97%` (`XSV1 v2` `52.46` enc / `123.54` dec MiB/s) trails `Anim WebP lossless` (`3.66%` at `4.88` MiB/s) and `WebP lossless` (`5.65%` at `3.51` MiB/s); optional `xvm_v3_lazy_vfs` was skipped (no sibling `xeno-osfs`). On scrolling `superspear_pulse_v2`, `P-SCRL` beats `Anim WebP lossless` (`0.83%` vs `0.93%`).
- `XVL1` GF(2) recovery (`xvl_heal_at`) requires known distinct byte offsets and caps unique recovery at `k <= 4` bytes per 32-bit CRC32C header (rank-deficient subsets return `-1`). `xvl_mitm_4holes_scratch` requires 4 non-overlapping candidate sets (`M <= 256` each) plus a caller-supplied scratch buffer and oracle callback. CRC32C is not cryptographic authentication.
- The committed `data/screen.mp4` compresses to `9.17%` of raw (legacy v1 `types {0:5, 4:85}`), not the `3.60%` of the original unbundled screen capture.
- `video/xeno_swarm_visual.py`, `tests/test_swarm_visual.py`, and `video/bench_ui_suite.py` require `Pillow` (`PIL`); the `xl-c99` eviction backend is optional and only loads when the sibling `../xeno-lang` repo is present.
- `tans10_compress`/`tans10_decompress` in `video/xeno_full_suite.c` assume `N % 8 == 0` (always padded by `mode3_rgb2d`); `video/xeno_tans11.h` handles arbitrary `N >= 1`.
- `video/player.py` is a Windows-oriented reference decoder (`ctypes.windll`), not a cross-platform real-time player.
- NVENC side path (`video/xeno_nvenc.{c,h}`): requires `ffnvcodec_nvEncodeAPI.h` n12.0.16.0 (API 12.0), rejects `< 160×120` in lossless 4:4:4 mode, and ships no H.264 decoder (framing/size smoke test only).

## XENO 20-Site Ecosystem Observatory

| Repository | Layer | Live GitHub Pages |
| :--- | :--- | :--- |
| **[`bahira/bahira.github.io`](https://github.com/bahira/bahira.github.io)** | Central Silicon Studio Hub (14 zero-import WASMs) | **[bahira.github.io](https://bahira.github.io/)** |
| **[`bahira/xeno`](https://github.com/bahira/xeno)** | Lossless `BF16`, `DS41-Fast`, `SimpleLoop` `LoopKV`, CUDA | **[bahira.github.io/xeno](https://bahira.github.io/xeno/)** |
| **[`bahira/xeno-lang`](https://github.com/bahira/xeno-lang)** | `XL v2.6.1` (`C99 / AVX-512 VNNI / 0-import WASM32 SIMD128 / CUDA / WGSL, 11-tool MCP + SE(3) WASM + Lean 4 proofs`) | **[bahira.github.io/xeno-lang](https://bahira.github.io/xeno-lang/)** |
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
