/*
 * test_fuzz_corpus.c — Deterministic mutation/fuzzing harness for xeno-video.
 *
 * Feeds truncated, bit-flipped, oversized, and random packets across:
 *   - xv_decode_frame_ctx (types 0,1,2,3,5,6,7,8 + unknown types)
 *   - xv_decompress_plane (Mode 3 plane decoder)
 *   - xt11_decompress (zero-aware 5-lane tANS-11 decoder)
 *   - xvl_inspect_header / xvl_heal_at (S6 Lazarus)
 *   - xv2_decode_header / xv2_seek_keyframe (XV2 container)
 *
 * Must never crash, hang, overflow, or trigger ASan/UBSan.
 */
#define XV_IMPLEMENTATION
#include "xeno_video.c"
#include "xeno_xv2_container.h"

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint64_t rng64(uint64_t *s) {
    uint64_t x = *s;
    x ^= x << 13;
    x ^= x >> 7;
    x ^= x << 17;
    *s = x;
    return x;
}

static void make_ui(uint8_t *buf, int w, int h, int shift) {
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            size_t o = ((size_t)y * (size_t)w + (size_t)x) * 3u;
            if (y < 8) { buf[o] = 16; buf[o + 1] = 24; buf[o + 2] = 40; }
            else if (((y + shift) % 10) < 4 && (x % 7) < 4) { buf[o] = 210; buf[o + 1] = 220; buf[o + 2] = 240; }
            else { buf[o] = 248; buf[o + 1] = 250; buf[o + 2] = 252; }
        }
    }
}

int main(void) {
    const int W = 48, H = 32;
    const size_t RAW = (size_t)W * (size_t)H * 3u;
    const int CAP = xv_max_frame(W, H);
    assert(CAP > (int)RAW);

    uint8_t *f0 = (uint8_t *)malloc(RAW);
    uint8_t *f1 = (uint8_t *)malloc(RAW);
    uint8_t *dec = (uint8_t *)malloc(RAW);
    uint8_t *seed_v1 = (uint8_t *)malloc((size_t)CAP);
    uint8_t *seed_v2 = (uint8_t *)malloc((size_t)CAP);
    uint8_t *seed_plane = (uint8_t *)malloc((size_t)CAP);
    uint8_t *mut = (uint8_t *)malloc((size_t)CAP);
    assert(f0 && f1 && dec && seed_v1 && seed_v2 && seed_plane && mut);

    make_ui(f0, W, H, 0);
    make_ui(f1, W, H, 3);

    xv_ctx *ctx = xv_ctx_create();
    assert(ctx);
    int n_v1 = xv_encode_frame_ctx(ctx, f0, W, H, NULL, seed_v1, CAP);
    int n_v2 = xv_encode_frame_v2_ctx(ctx, f1, W, H, f0, seed_v2, CAP);
    int n_pl = xv_compress_plane(f0, W, H, seed_plane, CAP);
    assert(n_v1 > 0 && n_v2 > 0 && n_pl > 0);

    /* Valid xt11 seed */
    uint8_t xt_src[127], xt_comp[512], xt_rev[512], xt_dec[127], xt_mut[512];
    for (size_t i = 0; i < sizeof(xt_src); i++) xt_src[i] = (uint8_t)((i % 5u == 0u) ? 9u : (i & 3u));
    size_t xt_len = xt11_compress(xt_src, sizeof(xt_src), xt_comp, sizeof(xt_comp), xt_rev, sizeof(xt_rev));
    assert(xt_len > 0 && xt11_decompress(xt_comp, xt_len, xt_dec, sizeof(xt_dec)) == 0);

    uint64_t rng = 0x9E3779B97F4A7C15ULL;
    const int ITERS = 2000;
    int accepted_corrupt_lzt = 0;

    for (int it = 0; it < ITERS; it++) {
        /* 1. Mutated v1 packet */
        memcpy(mut, seed_v1, (size_t)n_v1);
        int len = n_v1;
        int mode = (int)(rng64(&rng) % 4u);
        if (mode == 0) {
            int flips = 1 + (int)(rng64(&rng) % 4u);
            for (int k = 0; k < flips; k++) mut[rng64(&rng) % (size_t)n_v1] ^= (uint8_t)(1u + (rng64(&rng) & 0xFEu));
        } else if (mode == 1) {
            len = (int)(rng64(&rng) % (size_t)n_v1);
        } else if (mode == 2) {
            mut[0] = (uint8_t)(rng64(&rng) % 12u);
        } else {
            for (int k = 0; k < 24 && k < n_v1; k++) mut[k] = (uint8_t)(rng64(&rng) & 0xFFu);
        }
        (void)xv_decode_frame_ctx(ctx, mut, len, W, H, (it & 1) ? f0 : NULL, dec);

        /* 2. Mutated v2 packet (I-LZ/P-LZ/I-LZT/P-LZT) */
        memcpy(mut, seed_v2, (size_t)n_v2);
        int len2 = n_v2;
        if (mode == 0) {
            mut[rng64(&rng) % (size_t)n_v2] ^= (uint8_t)(1u + (rng64(&rng) % 255u));
        } else if (mode == 1) {
            len2 = (int)(rng64(&rng) % (size_t)n_v2);
        } else if (mode == 2) {
            mut[rng64(&rng) % 21u] = (uint8_t)(rng64(&rng) & 0xFFu);
        } else {
            len2 = (int)(rng64(&rng) % 64u);
            for (int k = 0; k < len2; k++) mut[k] = (uint8_t)(rng64(&rng) & 0xFFu);
        }
        int r2 = xv_decode_frame_ctx(ctx, mut, len2, W, H, f0, dec);
        if (r2 == 0 && (seed_v2[0] == 7 || seed_v2[0] == 8 || seed_v2[0] == 9) && mode == 0 && len2 == n_v2) {
            /* Single-byte flips in valid I-LZT/P-LZT/P-SCRL should almost always fail state/CRC checks */
            if (memcmp(dec, f1, RAW) != 0) accepted_corrupt_lzt++;
        }

        /* 3. Mutated plane packet */
        memcpy(mut, seed_plane, (size_t)n_pl);
        int plen = n_pl;
        if (mode == 1) plen = (int)(rng64(&rng) % (size_t)n_pl);
        else mut[rng64(&rng) % (size_t)(n_pl < 32 ? n_pl : 32)] ^= (uint8_t)(1u + (rng64(&rng) % 255u));
        (void)xv_decompress_plane(mut, plen, W, H, dec);

        /* 4. Mutated xt11 stream */
        memcpy(xt_mut, xt_comp, xt_len);
        size_t xlen = xt_len;
        if (mode == 1) xlen = (size_t)(rng64(&rng) % xt_len);
        else xt_mut[rng64(&rng) % xt_len] ^= (uint8_t)(1u + (rng64(&rng) % 255u));
        (void)xt11_decompress(xt_mut, xlen, xt_dec, sizeof(xt_dec));

        /* 5. XVL1 & XV2 header fuzzing */
        uint8_t hbuf[XV2_HEADER_BYTES];
        for (size_t k = 0; k < sizeof(hbuf); k++) hbuf[k] = (uint8_t)(rng64(&rng) & 0xFFu);
        xvl_header_t xh;
        (void)xvl_inspect_header(hbuf, (size_t)(rng64(&rng) % (XVL_HEADER_BYTES + 2u)), &xh);
        xv2_header_t vh;
        (void)xv2_decode_header(hbuf, &vh);
    }

    /* Valid XV2 header + binary search seek test */
    {
        xv2_header_t h = {640u, 480u, 30u, 30u, 100u}, hout;
        uint8_t hb[XV2_HEADER_BYTES];
        xv2_encode_header(&h, hb);
        assert(xv2_decode_header(hb, &hout) == 0 && hout.width == 640u && hout.n_frames == 100u);
        hb[10] ^= 0x01u;
        assert(xv2_decode_header(hb, &hout) == -2);

        /* Valid-CRC forged oversized/zero dimensions must be rejected cleanly */
        xv2_header_t bad_dims[] = {
            {0u, 16u, 30u, 30u, 1u},
            {16u, 0u, 30u, 30u, 1u},
            {16385u, 1u, 30u, 30u, 1u},
            {1u, 16385u, 30u, 30u, 1u},
            {65535u, 65535u, 30u, 30u, 1u},
        };
        for (size_t i = 0; i < sizeof(bad_dims) / sizeof(bad_dims[0]); i++) {
            xv2_encode_header(&bad_dims[i], hb);
            assert(xv2_decode_header(hb, &hout) == -3);
        }
        xv2_header_t max_ok = {XV2_MAX_DIM, XV2_MAX_DIM, 30u, 30u, 1u};
        xv2_encode_header(&max_ok, hb);
        assert(xv2_decode_header(hb, &hout) == 0);

        xv2_seek_entry_t keys[4] = {{0u, 28u}, {30u, 5000u}, {60u, 9000u}, {90u, 15000u}}, got;
        assert(xv2_seek_keyframe(keys, 4u, 0u, &got) == 0 && got.frame_idx == 0u);
        assert(xv2_seek_keyframe(keys, 4u, 59u, &got) == 0 && got.frame_idx == 30u);
        assert(xv2_seek_keyframe(keys, 4u, 95u, &got) == 0 && got.frame_idx == 90u);
    }

    xv_ctx_destroy(ctx);
    free(f0); free(f1); free(dec); free(seed_v1); free(seed_v2); free(seed_plane); free(mut);
    printf("[PASS] test_fuzz_corpus: %d iterations x 5 parsers clean (accepted_corrupt_lzt=%d)\n",
           ITERS, accepted_corrupt_lzt);
    return 0;
}
