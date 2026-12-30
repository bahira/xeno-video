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
    /* P-LZ / P-LZT without prev rejected */
    assert(xv_encode_frame_v2_ctx(c1, ui0, W, H, NULL, enc1, CAP) > 0);
    assert(xv_decode_frame_ctx(c1, enc2, p_v2, W, H, NULL, dec) == -1 || (enc2[0] != 6 && enc2[0] != 8));

    /* 6. Direct I-LZT/P-LZT corrupt headers rejected (bad lz_len, truncated, bad t_len) */
    uint8_t bad_lzt_huge[23] = {7, 18, 0, 0, 0, 64, 1, 0, 0, 180, 0, 0, 0, 0xFF, 0xFF, 0xFF, 0xFF, 2, 0, 0, 0, 0xFF, 0};
    assert(xv_decode_frame_ctx(c1, bad_lzt_huge, sizeof(bad_lzt_huge), W, H, NULL, dec) == -1);
    uint8_t bad_lzt_tlen[22] = {7, 17, 0, 0, 0, 64, 1, 0, 0, 180, 0, 0, 0, 4, 0, 0, 0, 99, 0, 0, 0, 0xFF};
    assert(xv_decode_frame_ctx(c1, bad_lzt_tlen, sizeof(bad_lzt_tlen), W, H, NULL, dec) == -1);

    /* 7. Standalone zero-aware 5-lane tANS-11: ALL tail lengths N = 1..300 + skew + corruption */
    {
        uint8_t src[300], comp[2048], rev[2048], rec[300];
        uint32_t s = 0x13579BDFu;
        for (size_t n = 1; n <= 300; n++) {
            for (size_t i = 0; i < n; i++) src[i] = (uint8_t)((xorshift32(&s) % 10u) < 7u ? 0u : (xorshift32(&s) & 7u));
            size_t cn = xt11_compress(src, n, comp, sizeof(comp), rev, sizeof(rev));
            assert(cn > 0);
            assert(xt11_decompress(comp, cn, rec, n) == 0);
            assert(memcmp(src, rec, n) == 0);
        }
        /* Constant single-symbol mode 0xFF */
        memset(src, 0x42, 77);
        size_t c1b = xt11_compress(src, 77, comp, sizeof(comp), rev, sizeof(rev));
        assert(c1b == 2 && comp[0] == 0xFF && comp[1] == 0x42);
        assert(xt11_decompress(comp, c1b, rec, 77) == 0 && memcmp(src, rec, 77) == 0);
        /* Extreme skew: 1 rare symbol + 299 zeros (exercises norm=1 / nb=11) */
        memset(src, 0, 300);
        src[137] = 255;
        size_t csk = xt11_compress(src, 300, comp, sizeof(comp), rev, sizeof(rev));
        assert(csk > 0 && xt11_decompress(comp, csk, rec, 300) == 0 && memcmp(src, rec, 300) == 0);
        /* Single bit-flip in payload or bad length rejected */
        assert(xt11_decompress(comp, csk - 1, rec, 300) == -1);
        comp[csk - 1] ^= 0x01;
        assert(xt11_decompress(comp, csk, rec, 300) == -1);
        printf("[PASS] xt11: N=1..300 tails, constant, extreme skew, and corrupt rejection PASS\n");
    }

    /* 8. M3 #53 Mode 3 header validation & xv_max_frame overflow guard */
    {
        int m3_n = xv_encode_frame_ctx(c1, ui0, W, H, NULL, enc1, CAP);
        assert(m3_n > 25 && enc1[0] == 0);
        uint8_t bad_m3[25];
        memcpy(bad_m3, enc1, sizeof(bad_m3));
        /* Oversized csz[0] */
        bad_m3[13] = 0xF0; bad_m3[14] = 0xFF; bad_m3[15] = 0xFF; bad_m3[16] = 0xFF;
        assert(xv_decode_frame_ctx(c1, bad_m3, (int)sizeof(bad_m3), W, H, NULL, dec) == -1);
        /* Zero csz[0] */
        bad_m3[13] = 0; bad_m3[14] = 0; bad_m3[15] = 0; bad_m3[16] = 0;
        assert(xv_decode_frame_ctx(c1, bad_m3, (int)sizeof(bad_m3), W, H, NULL, dec) == -1);
        /* Plane API validation */
        int pn = xv_compress_plane(ui0, W, H, enc1, CAP);
        assert(pn > 0);
        assert(xv_decompress_plane(enc1, pn, W, H, dec) == (int)RAW);
        assert(xv_decompress_plane(enc1, pn, W, H + 1, dec) == -1);
        assert(xv_decompress_plane(enc1, pn - 4, W, H, dec) == -1);
        uint8_t bad_p[64];
        memcpy(bad_p, enc1, 64);
        bad_p[8] = 0xF0; bad_p[9] = 0xFF; bad_p[10] = 0xFF; bad_p[11] = 0xFF;
        assert(xv_decompress_plane(bad_p, pn, W, H, dec) == -1);
        /* Overflow guard */
        assert(xv_max_frame(0, 100) == -1);
        assert(xv_max_frame(50000, 50000) == -1);
        printf("[PASS] M3 #53 Mode 3 header validation & overflow guards PASS\n");
    }

    /* 9. P-SCRL (type 9) 1D vertical scroll prediction: up, down, and invalid dy guards */
    {
        uint8_t *sc0 = (uint8_t *)malloc(RAW);
        uint8_t *sc1 = (uint8_t *)malloc(RAW);
        uint8_t *sc2 = (uint8_t *)malloc(RAW);
        assert(sc0 && sc1 && sc2);
        size_t stride = (size_t)W * 3u;
        uint32_t s = 0xCAFE1234u;
        for (int y = 0; y < H; y++) {
            for (int x = 0; x < W; x++) {
                size_t o = (size_t)y * stride + (size_t)x * 3u;
                uint32_t v = xorshift32(&s);
                if ((y % 12) >= 2 && (y % 12) <= 9 && (x % 6) < 4) {
                    sc0[o] = (uint8_t)(80u + (v & 127u));
                    sc0[o + 1] = (uint8_t)(120u + ((v >> 8) & 127u));
                    sc0[o + 2] = (uint8_t)(160u + ((v >> 16) & 63u));
                } else {
                    sc0[o] = 10u; sc0[o + 1] = 14u; sc0[o + 2] = 24u;
                }
            }
        }
        /* Scroll UP by 16 rows (sy = y + 16), new solid band at bottom */
        int dy_up = 16;
        for (int y = 0; y < H - dy_up; y++) memcpy(sc1 + (size_t)y * stride, sc0 + (size_t)(y + dy_up) * stride, stride);
        memset(sc1 + (size_t)(H - dy_up) * stride, 12, (size_t)dy_up * stride);
        int n_up = xv_encode_frame_v2_ctx(c1, sc1, W, H, sc0, enc1, CAP);
        assert(n_up > 0 && enc1[0] == 9);
        assert(xv_decode_frame_ctx(c2, enc1, n_up, W, H, sc0, dec) == 0);
        assert(memcmp(dec, sc1, RAW) == 0);

        /* Scroll DOWN by 12 rows (sy = y - 12), new solid band at top */
        int dy_dn = 12;
        memset(sc2, 18, (size_t)dy_dn * stride);
        for (int y = dy_dn; y < H; y++) memcpy(sc2 + (size_t)y * stride, sc0 + (size_t)(y - dy_dn) * stride, stride);
        int n_dn = xv_encode_frame_v2_ctx(c1, sc2, W, H, sc0, enc2, CAP);
        assert(n_dn > 0 && enc2[0] == 9);
        assert(xv_decode_frame_ctx(c2, enc2, n_dn, W, H, sc0, dec) == 0);
        assert(memcmp(dec, sc2, RAW) == 0);

        /* Compare vs non-scroll v1 Mode 3 */
        int n_up_v1 = xv_encode_frame_ctx(c1, sc1, W, H, sc0, enc2, CAP);
        assert(n_up_v1 > 0 && n_up < n_up_v1);
        printf("[PASS] P-SCRL (type 9): scroll_up v1=%d B vs v2=%d B (%.2fx), scroll_dn=%d B\n",
               n_up_v1, n_up, (double)n_up_v1 / (double)n_up, n_dn);

        /* Reject invalid dy values (0, +H, -H, INT32_MIN) and missing prev */
        uint8_t bad_scrl[27] = {9, 22, 0, 0, 0, 64, 1, 0, 0, 180, 0, 0, 0,
                                0, 0, 0, 0,  4, 0, 0, 0,  2, 0, 0, 0,  0xFF, 0};
        assert(xv_decode_frame_ctx(c1, bad_scrl, sizeof(bad_scrl), W, H, sc0, dec) == -1); /* dy=0 */
        uint32_t bad_dys[3] = {(uint32_t)H, (uint32_t)(-H), 0x80000000u};
        for (int k = 0; k < 3; k++) {
            memcpy(bad_scrl + 13, &bad_dys[k], 4);
            assert(xv_decode_frame_ctx(c1, bad_scrl, sizeof(bad_scrl), W, H, sc0, dec) == -1);
        }
        assert(xv_decode_frame_ctx(c1, enc1, n_up, W, H, NULL, dec) == -1);
        free(sc0); free(sc1); free(sc2);
    }

    xv_ctx_destroy(c1);
    xv_ctx_destroy(c2);
    free(ui0); free(ui1); free(grad); free(noise); free(dec); free(dec2); free(enc1); free(enc2);
    printf("[PASS] test_xv_v2: all round-trips, dual-ctx interleaving, and corrupt guards PASS\n");
    return 0;
}
