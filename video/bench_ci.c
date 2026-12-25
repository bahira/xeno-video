#define _POSIX_C_SOURCE 200809L
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define XV_IMPLEMENTATION
#include "xeno_video.c"
#include "xeno_video_lazarus.h"

static double now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1e3 + (double)ts.tv_nsec * 1e-6;
}

static void fill_ui_frame(uint8_t *buf, int w, int h, int fidx) {
    int shift = fidx * 3;
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            size_t o = ((size_t)y * (size_t)w + (size_t)x) * 3u;
            if (y < 28) {
                buf[o] = 15; buf[o + 1] = 23; buf[o + 2] = 42;
            } else if (x >= 20 + shift && x < 28 + shift && y >= 100 && y < 120) {
                buf[o] = 239; buf[o + 1] = 68; buf[o + 2] = 68;
            } else if ((y % 18) >= 6 && (y % 18) <= 11 && (x % 9) < 5 && x < w - 24) {
                buf[o] = 203; buf[o + 1] = 213; buf[o + 2] = 225;
            } else {
                buf[o] = 248; buf[o + 1] = 250; buf[o + 2] = 252;
            }
        }
    }
}

int main(void) {
    const int W = 640, H = 480, FRAMES = 20;
    const size_t RAW = (size_t)W * (size_t)H * 3u;
    const int CAP = xv_max_frame(W, H);

    uint8_t *prev = (uint8_t *)malloc(RAW);
    uint8_t *cur = (uint8_t *)malloc(RAW);
    uint8_t *dec_prev = (uint8_t *)malloc(RAW);
    uint8_t *dec = (uint8_t *)malloc(RAW);
    uint8_t *pkt = (uint8_t *)malloc((size_t)CAP);
    if (!prev || !cur || !dec_prev || !dec || !pkt) return 2;

    xv_ctx *enc_ctx = xv_ctx_create();
    xv_ctx *dec_ctx = xv_ctx_create();
    if (!enc_ctx || !dec_ctx) return 2;

    size_t total_comp = 0;
    double enc_ms = 0.0, dec_ms = 0.0;
    int mismatches = 0;

    for (int f = 0; f < FRAMES; f++) {
        fill_ui_frame(cur, W, H, f);
        const uint8_t *ref = (f == 0) ? NULL : prev;
        const uint8_t *dref = (f == 0) ? NULL : dec_prev;

        double t0 = now_ms();
        int n = xv_encode_frame_v2_ctx(enc_ctx, cur, W, H, ref, pkt, CAP);
        enc_ms += now_ms() - t0;
        if (n <= 0) return 3;
        total_comp += (size_t)n;

        double t1 = now_ms();
        int rc = xv_decode_frame_ctx(dec_ctx, pkt, n, W, H, dref, dec);
        dec_ms += now_ms() - t1;
        if (rc != 0 || memcmp(dec, cur, RAW) != 0) mismatches++;

        memcpy(prev, cur, RAW);
        memcpy(dec_prev, dec, RAW);
    }

    xv_ctx_destroy(enc_ctx);
    xv_ctx_destroy(dec_ctx);

    double total_raw = (double)RAW * (double)FRAMES;
    double ratio_pct = 100.0 * (double)total_comp / total_raw;
    double enc_mib_s = (total_raw / (1024.0 * 1024.0)) / (enc_ms / 1000.0);
    double dec_mib_s = (total_raw / (1024.0 * 1024.0)) / (dec_ms / 1000.0);
    double fps = (double)FRAMES / ((enc_ms + dec_ms) / 1000.0);

    /* S6 XENO-VIDEO-LAZARUS 64 KiB tile CRC32C + 1..4B healing */
    const uint32_t TILE_BYTES = 64u * 1024u;
    uint8_t *orig = (uint8_t *)malloc(TILE_BYTES);
    uint8_t *work = (uint8_t *)malloc(TILE_BYTES);
    if (!orig || !work) return 2;
    uint64_t rng = 0x517CC1B727220A95ULL;
    for (uint32_t i = 0; i < TILE_BYTES; i++) {
        rng = rng * 6364136223846793005ULL + 1442695040888963407ULL;
        orig[i] = (uint8_t)(rng >> 33);
    }
    xvl_header_t hdr;
    double tc0 = now_ms();
    for (int r = 0; r < 200; r++) xvl_seal_tile(orig, TILE_BYTES, &hdr);
    double crc_ms = now_ms() - tc0;
    double crc_mib_s = (200.0 * (double)TILE_BYTES / (1024.0 * 1024.0)) / (crc_ms / 1000.0);

    const size_t burst[4] = {4096, 4097, 4098, 4099};
    memcpy(work, orig, TILE_BYTES);
    for (int i = 0; i < 4; i++) work[burst[i]] ^= (uint8_t)(0x33u * (i + 1u));
    double th0 = now_ms();
    int rcb = xvl_heal_at(work, &hdr, burst, 4);
    double heal_ms = now_ms() - th0;
    int heal_ok = (rcb == 0 && memcmp(work, orig, TILE_BYTES) == 0) ? 1 : 0;

    /* Negative control: 5-byte corruption cannot recover exact original */
    memcpy(work, orig, TILE_BYTES);
    for (int i = 0; i < 4; i++) work[burst[i]] ^= 0xA5u;
    work[20000] ^= 0x01u;
    int rc5 = xvl_heal_at(work, &hdr, burst, 4);
    int neg5_ok = !(rc5 == 0 && memcmp(work, orig, TILE_BYTES) == 0) ? 1 : 0;

    free(orig); free(work);
    free(prev); free(cur); free(dec_prev); free(dec); free(pkt);

    printf("{\"repo\":\"xeno-video\",\"frames\":%d,\"mismatches\":%d,\"ratio_pct\":%.2f,"
           "\"enc_mib_s\":%.2f,\"dec_mib_s\":%.2f,\"roundtrip_fps\":%.2f,"
           "\"lazarus_crc_mib_s\":%.2f,\"lazarus_heal4_ms\":%.3f,\"lazarus_heal4_ok\":%d,\"lazarus_neg5_ok\":%d}\n",
           FRAMES, mismatches, ratio_pct, enc_mib_s, dec_mib_s, fps,
           crc_mib_s, heal_ms, heal_ok, neg5_ok);
    return (mismatches == 0 && heal_ok && neg5_ok) ? 0 : 1;
}
