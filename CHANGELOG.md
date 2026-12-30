# Changelog

All notable changes to `xeno-video` are documented in this file.

## [Unreleased]

### Added
- **CLI streaming `stdin` (`-`), `O(log K)` `seek`, and bit-exact `diff`** (`video/xeno_video_cli.c`): `encode ... -` patches header `n_frames` + CRC32C at EOF with dynamic `IDX1` array; `seek <in.xv2> <frame_idx> <out.rgb24>` jumps via `xv2_seek_keyframe()`; `diff <a.xv2> <b.xv2>` reports first mismatch frame/pixel bbox (`memcmp == 0`); extended `selftest` verifies all three.
- **Playwright E2E / agent recorder & golden-master verifier** (`video/xeno_playwright_recorder.py`, `tests/test_playwright_recorder.py`): `record` (`XSV1 v2`, optional JSON actions & `--arena-mib` RAM cap), `compare` (bit-exact `memcmp == 0` + red-highlight diff PNG heatmap), and `info`.
- **Scrolling terminal/CI log recorder** (`video/term_to_xv2.py`): renders ANSI-stripped monospace logs to RGB24 and streams into `xeno_video_cli encode -` or `.xsv1`. Measured on `git log -n 80 --stat` (`20× 960×540`, `31.1 MB` raw): **`0.65%` raw (`202,447 B`, `I-LZT:1, P-SCRL:19`), `6.43×` smaller than `PNG lvl=6` (`4.18%`)**, `570 ms` vs `584 ms`.
- **Pure freestanding zero-import `wasm32` decoder + `XVL1` GF(2) healer** (`video/xeno_wasm_decoder.c`, `video/wasm_shim/string.h`, `Makefile` `wasm` target, `tests/test_wasm_decoder.mjs`, CI `wasm32` job): **`10,050 B`**, 0 imports / 0 libc / 0 WASI, reuses `xeno_tans11.h` + `xeno_video_lazarus.h` directly; verified bit-exact across `skip`, `P-LZ`, `I-LZT`, `P-LZT`, `P-SCRL` plus 4-byte GF(2)³² self-healing.
- **Zero-extra-dep `.xv2` ML dataset loader** (`video/xeno_dataset.py`, `tests/test_xeno_dataset.py`): CRC32C-verified `IDX1`/`XVE2` `O(log K)` random-access `get_frame()`, 1-slot sequential cache, zero-decode `scan_frames()` extracting `skip` flags & exact `P-SCRL` `dy` labels, `get_transition()` / `iter_clips()`, sparse ViT `changed_patch_mask()`, JSONL `export_manifest()`, and optional lazy `rgb_to_numpy()` / `to_torch_dataset()` adapters. Measured on `git log -n 80 --stat` (`20× 960×540`, `29.66 MiB` raw → `194,204 B` = **`0.624%`**): scan **`0.357 ms`** (`19/19` `dy=+36`), decode **`84.91 fps` (`125.93 MiB/s`)**, mean active ViT-16 patches **`42.45%`**.
- **Google Colab T4 notebook** (`notebooks/xeno_video_t4_colab.ipynb`): end-to-end lab covering native C99 build, `term_to_xv2` `.xv2` shard creation, 3-byte GF(2)³² self-healing & `IDX1` `seek`, zero-decode `P-SCRL` `dy` scan + ViT-16 patch manifest, PyTorch `DataLoader` FP16 AMP (`GradScaler`) training demo on T4, 6-workload codec suite, and optional `wasm32` check.

## [2.1.0] - 2026-12-30

### Added
- **1D vertical scroll prediction (`type 9 = P-SCRL`)** in `video/xeno_video.c` (wire format `[u8 9][u32 psz=20+t_len][u32 w][u32 h][i32 dy][u32 lz_len][u32 t_len][tans11_bytes]`): row-fingerprinted FNV-1a + exact `memcmp` majority vote (`dy` histogram) using lazy `scrl_delta` buffer, probed only when standard `P` exceeds `raw / 64`. Strict decode validation (`prev != NULL`, `0 < |dy| < h`, `t_len + 20 == psz`, `1 <= lz_len <= raw + 128`). Cuts `terminal_10f` from `5.54%` to **`0.81%`** (**`6.84×`**, `15.33× < v1`, `3.12× < PNG lvl=6`, `122.99 ms`).
- **`--root` CLI option** and graceful skip of optional `xvm_v3_lazy_vfs` (when sibling `xeno-osfs` is absent) in `video/bench_swarm_visual.py`.
- **`P-SCRL` unit tests** (`video/test_xv_v2.c` #9: scroll up `145,926 → 81 B`, `1801.56×`, scroll down `98 B`, invalid `dy` / `NULL prev` guards), corrupt `type 9` fuzz check (`tests/test_fuzz_corpus.c`), and `XSV1 v2` regression test (`tests/test_swarm_visual.py::test_xsv1_v2_scroll_and_lzt_roundtrip`).

### Fixed
- **Missing `prev` reference for `P-LZT` (`8`) and `P-SCRL` (`9`)** in `video/bench_swarm_visual.py` and `video/xeno_swarm_visual.py` (`unpack_xsv1`), caught live by headless Chrome `158.0.8127.36` benchmark.

### Benchmarked
- Re-ran `video/bench_swarm_visual.py` with Playwright + Chrome `158.0.8127.36` (`44× 1280×720`, `116.02 MiB` raw, standalone HTML fetched from `bahira/*`, `errors: []`): `.xv v2` / `XSV1 v2` dropped from `18.02%` (prior `5/6` baseline) to **`8.97%`** (`XSV1 v2` `52.46` enc / `123.54` dec MiB/s); `superspear_pulse_v2` hit **`0.83%`** (`I-LZT:1, P-SCRL:4, skip:7`, beating `Anim WebP lossless` `0.93%`).

## [2.0.0] - 2026-12-30

### Added
- **Portable zero-aware 5-lane GPR-only `tANS-11` (`video/xeno_tans11.h`)**: pure ISO C99 entropy coder (no AVX2/BMI2/FPU/stdlib), exact arbitrary-length tail handling (`N >= 1`), fail-closed header/state/consumption checks. Wired into `.xv v2` as frame types `7=I-LZT` and `8=P-LZT`.
- **Canonical `.xv2` container (`video/xeno_xv2_container.h`)**: CRC32C-protected 28-byte header, per-frame `XVL1` integrity seals, and CRC32C-verified `IDX1`/`XVE2` footer seek index (`O(log K)` keyframe lookup).
- **Public C API header (`video/xeno_video.h`)** and **standalone C CLI (`video/xeno_video_cli.c`)** (`info`, `verify`, `encode`, `decode`, `heal`, `selftest`).
- **Out-of-tree `Makefile`** (`all`, `lib`, `cli`, `test`, `asan`, `portable`, `fuzz`, `bench`, `verify-py`, `clean` — zero build artifacts inside the repo).
- **Freestanding zero-alloc Meet-in-the-Middle recovery (`xvl_mitm_4holes_scratch`)** in `video/xeno_video_lazarus.h` (up to `256^4 = 4.29e9` candidate combinations via homogeneous CRC32C delta + oracle callback; `hot_path_heap_allocs == 0`).
- **Deterministic fuzzing harness (`tests/test_fuzz_corpus.c`)** across v1/v2/plane/`tANS-11`/`XVL1`/`XV2` decoders (2,000 iterations under ASan/UBSan).
- **M3 `#53` integrity verifier (`video/verify_integrity.py`)** and **pure-stdlib `XV01` backward-compatibility test (`tests/test_xv01_compat.py`)** verifying all 90 frames (`types {0:5, 4:85}`) of committed `data/screen.xv`.
- **Reproducible UI benchmark suite (`video/bench_ui_suite.py`)** comparing v1 Mode 3, v2 LZ+tANS-11, PNG lvl=6, and lossless WebP with SHA-256 receipt (`docs/receipts/codec_bench_receipt.json`).
- **Dual-compiler CI (`GCC` + `Clang`)** with portable `-mno-avx2`, `Makefile` targets, strict `-fsanitize=address,undefined -fno-sanitize-recover=all`, and `tests/test_swarm_visual.py`.
- **`SECURITY.md`** and **`CHANGELOG.md`**.

### Changed
- **`xv_encode_frame_v2_ctx()` fast-path**: tries skip + LZ77 + `tANS-11` first and skips the expensive Mode 3 `tANS-10` pass when the packet is already `<= raw / 32` (`3.125%`).
- **`video/xeno_swarm_visual.py`**: defaults to bundled `video/xeno_full_suite.c`, tracks header `mtime`s, and maps `7: "I-LZT", 8: "P-LZT"`.
- **`docs/index.html`** and **`README.md`**: synced with current metrics, architecture, API, CLI, and honest limits.

### Fixed
- **M3 `#53` decoder bounds checks (`video/xeno_video.c`)**: validates `c0/c1/c2`, `tANS-10` sub-headers (`sum(norm) == 1024`, duplicates, lane lengths), `xv_decompress_plane` (`W/H/c0/c1/c2`), `lz_len <= raw + 128`, and `xv_max_frame` integer overflow.
- **UBSan unaligned accesses (`video/xeno_full_suite.c`)**: replaced misaligned `uint16_t*`/`uint32_t*`/`uint64_t*` casts in `tans10_compress`, `tans10_decompress`, `encode_mode3_rgb2d`, and `decode_mode3_rgb2d` with `memcpy`.
- **Portable x86 `-mno-avx2` builds (`video/xeno_full_suite.c`)**: guarded AVX2/BMI2 blocks with `__AVX2__ && __BMI2__` and `arm_neon.h` with `__aarch64__`.
- **Duplicate-offset rejection** in `xvl_heal_at()` (`video/xeno_video_lazarus.h`).

## [1.0.0] - 2026-12-25
- Reentrant `xv_ctx` + `.xv v2` (`5=I-LZ`, `6=P-LZ`), S6 `XENO-VIDEO-LAZARUS` SSE4.2 + zero-alloc inspector, optional GB10 `NVENC` side path, `aarch64` bundled `xeno_full_suite.c`, MIT license standardization, CI & Shift-Left gates.
