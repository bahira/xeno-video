# Security Policy

## Supported Versions

Only the latest release / `main` branch of `bahira/xeno-video` receives security fixes.

## Threat Model & Guarantees

- **Untrusted compressed inputs**: `xv_decode_frame_ctx()`, `xv_decompress_plane()`, `xt11_decompress()`, `xvl_inspect_header()`, `xvl_heal_at()`, `xvl_mitm_4holes_scratch()`, and `xv2_decode_header()` enforce strict bounds, magic, size, duplicate-offset, and overflow validation before allocating or reading payload data.
- **Integrity vs. confidentiality**: `XVL1` CRC32C (`xeno_video_lazarus.h`) detects accidental corruption and heals up to 4 known corrupted bytes; CRC32C is **not** cryptographic authentication against an active adversary. For adversarial tampering, wrap containers with an external MAC/signature (e.g., Ed25519 / SHA-256).
- **CI hardening**: `tests/test_fuzz_corpus.c`, `video/test_lazarus_hardening.c`, and `video/test_xv_v2.c` run under `-Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all` and `-DXVL_TEST_WRAP_ALLOC` (`hot_path_heap_allocs == 0`).

## Reporting a Vulnerability

Please open a private security advisory on GitHub (`Security -> Advisories -> Report a vulnerability`) in [`bahira/xeno-video`](https://github.com/bahira/xeno-video/security/advisories) with a minimal reproducing input, compiler flags, and expected vs. observed behavior. Do not post exploit payloads in public issues before triage.
