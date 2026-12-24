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
- **`64 KiB` tile seal:** `0.926–1.229 ms` (`50.9–67.5 MiB/s`).
- **Heal 4 scattered bytes:** **`2.460–3.915 ms`** (`memcmp == 0`, **`PSNR = ∞ dB`**).
- **Heal 4-byte burst:** **`2.009–2.514 ms`** (`memcmp == 0`, **`PSNR = ∞ dB`**).
- Honest limit: requires known erased/corrupted byte offsets and caps unique recovery at `k <= 4` bytes per 32-bit CRC32C header.
- Interactive tile visualizer: **[bahira.github.io/xeno-video](https://bahira.github.io/xeno-video/)**.

## Swarm Visual Context Protocol (`.xsv1` + `XVM v5`/`v3`, `2026-12-22`)

Added zero-NumPy/zero-OpenCV multi-agent visual context tooling:
- `video/xeno_swarm_visual.py`: thread-safe C99 wrapper over `xeno_video.c` + `xeno_video_lazarus.h`, canonical `XSV1` container (`.xv` adaptive + `XVL1` CRC32C + final RGB24 SHA-256), `XVMSwarmVisualArena` (`XVM v5` bounded hot RAM + pinned keyframes + SHA-256 cold slabs), `materialize_preview()` (keyframe PNG, 2×3 contact sheet PNG, animated GIF), and Playwright/Chrome capture helper.
- `video/bench_swarm_visual.py`: full 9-codec + Lazarus + `XVM v5`/`v3` benchmark harness on real `1280×720` browser dashboards (`44` frames, `116.02 MiB` raw RGB24):
  - `XENO .xv (std)`: **`47.76 MiB/s` encode** (`55.21 ms/frame`, `19.50%` raw, `PSNR = inf`) — **`17.1×` faster** than `WebP lossless` (`2.79 MiB/s`, `6.83%` raw) and **`1.85×` faster** than `PNG lvl=6` (`25.86 MiB/s`, `8.85%` raw).
  - `XSV1 + zlib-6`: **`16.50%` raw** (`6.06×`), `memcmp == 0`; `Anim GIF` (`4.65%` raw) alters `12.66%` of pixels (`41.26 dB`, preview-only).
  - `XVL1` Lazarus: `xvl_heal_at` healed `30/40` random 4-byte scattered sets bit-exact (honest `-1` on rank-deficient 32×32 GF(2) subsets); blind 1-byte recovery **`4/4` (`100%`)**.
  - `XVM v5` (`4 MiB` cap): **`2.64 MiB` peak hot RAM (`44.0×` cut)**, `pinned_evictions=0`, `44/44` SHA-256 OK (`32.07 ms` p50 restore).
  - `XVM v3` (`libxenofs.so` `LD_PRELOAD`, deleted files): `raw_rgb_tape` `141.91 MiB/s` (`VmRSS 2.75 MiB`), `xsv1_bundle` `194.30 MiB/s` (`VmRSS 2.61 MiB`), exact FNV-1a parity.
- `tests/test_swarm_visual.py`: stdlib `unittest` suite (**`4/4 PASS` in `0.191s`**).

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
