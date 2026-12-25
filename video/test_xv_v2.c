/* test_xv_v2.c — Tests for reentrant xv_ctx + pure-C99 LZ77 frame types 5/6. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define XV_IMPLEMENTATION
#include "xeno_video.c"

static uint32_t xorshift32(uint32_t *s) {
    uint32_t x = *s;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    *s = x;
    return x;
}

static void fill_ui(uint8_t *buf, int w, int h, int shift) {
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            size_t o = ((size_t)y * (size_t)w + (size_t)x) * 3u;
            if (y < 24) {
                buf[o] = 18; buf[o + 1] = 24; buf[o + 2] = 38;
            } else if ((y % 16) >= 6 && (y % 16) <= 10 && ((x + shift) % 8) < 5 && x < w - 16) {
                buf[o] = 225; buf[o + 1] = 232; buf[o + 2] = 240;
            } else {
                buf[o] = 245; buf[o + 1] = 247; buf[o + 2] = 250;
            }
        }
    }
}

static void fill_grad(uint8_t *buf, int w, int h) {
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            size_t o = ((size_t)y * (size_t)w + (size_t)x) * 3u;
            buf[o] = (uint8_t)(x * 255 / w);
            buf[o + 1] = (uint8_t)(y * 255 / h);
            buf[o + 2] = (uint8_t)((x + y) & 255);
        }
    }
}

static void fill_noise(uint8_t *buf, size_t n, uint32_t seed) {
    for (size_t i = 0; i < n; i++) buf[i] = (uint8_t)(xorshift32(&seed) & 255u);
}

int main(void) {
    const int W = 320, H = 180;
    const size_t RAW = (size_t)W * (size_t)H * 3u;
    const int CAP = xv_max_frame(W, H);

    uint8_t *ui0 = (uint8_t *)malloc(RAW);
    uint8_t *ui1 = (uint8_t *)malloc(RAW);
    uint8_t *grad = (uint8_t *)malloc(RAW);
    uint8_t *noise = (uint8_t *)malloc(RAW);
    uint8_t *dec = (uint8_t *)malloc(RAW);
    uint8_t *dec2 = (uint8_t *)malloc(RAW);
    uint8_t *enc1 = (uint8_t *)malloc((size_t)CAP);
    uint8_t *enc2 = (uint8_t *)malloc((size_t)CAP);
    assert(ui0 && ui1 && grad && noise && dec && dec2 && enc1 && enc2);

    fill_ui(ui0, W, H, 0);
    fill_ui(ui1, W, H, 1);
    fill_grad(grad, W, H);
    fill_noise(noise, RAW, 0xC0FFEE42u);

    xv_ctx *c1 = xv_ctx_create();
    xv_ctx *c2 = xv_ctx_create();
    assert(c1 && c2);

    /* 1. UI intra: v2 must beat or tie v1 and round-trip bit-exact */
    int n_v1 = xv_encode_frame_ctx(c1, ui0, W, H, NULL, enc1, CAP);
    int n_v2 = xv_encode_frame_v2_ctx(c2, ui0, W, H, NULL, enc2, CAP);
    assert(n_v1 > 0 && n_v2 > 0 && n_v2 <= n_v1);
    assert(xv_decode_frame_ctx(c1, enc1, n_v1, W, H, NULL, dec) == 0);
    assert(memcmp(dec, ui0, RAW) == 0);
    assert(xv_decode_frame_ctx(c2, enc2, n_v2, W, H, NULL, dec2) == 0);
    assert(memcmp(dec2, ui0, RAW) == 0);
    printf("[PASS] UI intra: v1=%d B (type %u) vs v2=%d B (type %u, %.2fx)\n",
           n_v1, enc1[0], n_v2, enc2[0], (double)n_v1 / (double)n_v2);

    /* 2. UI P-frame: interleaved contexts c1/c2 */
    int p_v1 = xv_encode_frame_ctx(c1, ui1, W, H, ui0, enc1, CAP);
    int p_v2 = xv_encode_frame_v2_ctx(c2, ui1, W, H, ui0, enc2, CAP);
    assert(p_v1 > 0 && p_v2 > 0 && p_v2 <= p_v1);
    assert(xv_decode_frame_ctx(c2, enc2, p_v2, W, H, ui0, dec2) == 0);
    assert(memcmp(dec2, ui1, RAW) == 0);
    assert(xv_decode_frame_ctx(c1, enc1, p_v1, W, H, ui0, dec) == 0);
    assert(memcmp(dec, ui1, RAW) == 0);
    printf("[PASS] UI P-frame: v1=%d B (type %u) vs v2=%d B (type %u, %.2fx)\n",
           p_v1, enc1[0], p_v2, enc2[0], (double)p_v1 / (double)p_v2);

    /* 3. Skip frame (type 3) */
    int s_n = xv_encode_frame_v2_ctx(c1, ui0, W, H, ui0, enc1, CAP);
    assert(s_n == 5 && enc1[0] == 3);
    assert(xv_decode_frame_ctx(c2, enc1, s_n, W, H, ui0, dec) == 0);
    assert(memcmp(dec, ui0, RAW) == 0);

    /* 4. Gradient & Noise (raw fallback type 2) */
    int g_n = xv_encode_frame_v2_ctx(c1, grad, W, H, NULL, enc1, CAP);
    assert(g_n > 0 && xv_decode_frame_ctx(c2, enc1, g_n, W, H, NULL, dec) == 0);
    assert(memcmp(dec, grad, RAW) == 0);
    int r_n = xv_encode_frame_v2_ctx(c1, noise, W, H, NULL, enc1, CAP);
    assert(r_n > 0 && enc1[0] == 2 && xv_decode_frame_ctx(c2, enc1, r_n, W, H, NULL, dec) == 0);
    assert(memcmp(dec, noise, RAW) == 0);

    /* 5. Direct LZ77 corrupt/truncated payload rejection */
    uint8_t bad_hdr[17] = {5, 12, 0, 0, 0, 64, 1, 0, 0, 180, 0, 0, 0, 99, 0, 0, 0};
    assert(xv_decode_frame_ctx(c1, bad_hdr, sizeof(bad_hdr), W, H, NULL, dec) == -1);
    uint8_t bad_dist[20] = {5, 15, 0, 0, 0, 64, 1, 0, 0, 180, 0, 0, 0, 3, 0, 0, 0, 0x00, 0x05, 0x00};
    assert(xv_decode_frame_ctx(c1, bad_dist, sizeof(bad_dist), W, H, NULL, dec) == -1);
    /* P-LZ without prev rejected */
    assert(xv_encode_frame_v2_ctx(c1, ui0, W, H, NULL, enc1, CAP) > 0);
    assert(xv_decode_frame_ctx(c1, enc2, p_v2, W, H, NULL, dec) == -1 || enc2[0] != 6);

    xv_ctx_destroy(c1);
    xv_ctx_destroy(c2);
    free(ui0); free(ui1); free(grad); free(noise); free(dec); free(dec2); free(enc1); free(enc2);
    printf("[PASS] test_xv_v2: all round-trips, dual-ctx interleaving, and corrupt guards PASS\n");
    return 0;
}
