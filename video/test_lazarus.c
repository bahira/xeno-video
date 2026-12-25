/*
 * Unit tests & benchmark for S6 XENO-VIDEO-LAZARUS (CRC32C GF(2) 1..4 B heal).
 */
#define _POSIX_C_SOURCE 200809L
#include "xeno_video_lazarus.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static double now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1e3 + (double)ts.tv_nsec * 1e-6;
}

int main(void) {
    const uint32_t TILE_BYTES = 64u * 1024u; /* 64 KiB lossless RGB tile */
    uint8_t *orig = (uint8_t *)malloc(TILE_BYTES);
    uint8_t *work = (uint8_t *)malloc(TILE_BYTES);
    if (!orig || !work) return 1;

    uint64_t rng = 0xDEADBEEFCAFE1234ULL;
    for (uint32_t i = 0; i < TILE_BYTES; i++) {
        rng = rng * 6364136223846793005ULL + 1442695040888963407ULL;
        orig[i] = (uint8_t)(rng >> 33);
    }

    /* 0. Hardware SSE4.2 vs software table parity (all tail lengths 0..63 + full 64 KiB) */
    for (size_t ln = 0; ln <= 63u; ln++) {
        if (xvl_crc32c(orig, ln) != xvl_crc32c_sw(orig, ln)) {
            fprintf(stderr, "FAIL: CRC32C hw/sw mismatch at len=%zu\n", ln);
            return 7;
        }
    }
    if (xvl_crc32c(orig, TILE_BYTES) != xvl_crc32c_sw(orig, TILE_BYTES)) {
        fprintf(stderr, "FAIL: CRC32C hw/sw mismatch at TILE_BYTES\n");
        return 8;
    }

    xvl_header_t hdr;
    double t0 = now_ms();
    xvl_seal_tile(orig, TILE_BYTES, &hdr);
    double seal_ms = now_ms() - t0;

    /* 1. Intact verify */
    memcpy(work, orig, TILE_BYTES);
    if (xvl_verify_tile(work, &hdr) != 0) {
        fprintf(stderr, "FAIL: intact tile rejected\n");
        return 2;
    }

    /* 2. Heal 1, 2, 3, and 4 scattered corrupted bytes (PSNR = inf, memcmp == 0) */
    const size_t offs[4] = {17, 1024, 32769, 65001};
    const uint8_t xor_pat[4] = {0xA5, 0x3C, 0xFF, 0x5A};
    double last_heal_ms = 0.0;
    for (size_t k = 1; k <= 4; k++) {
        memcpy(work, orig, TILE_BYTES);
        for (size_t i = 0; i < k; i++) work[offs[i]] ^= xor_pat[i];
        if (xvl_verify_tile(work, &hdr) == 0) {
            fprintf(stderr, "FAIL: corrupted k=%zu tile not detected\n", k);
            return 3;
        }
        double th0 = now_ms();
        int rc = xvl_heal_at(work, &hdr, offs, k);
        last_heal_ms = now_ms() - th0;
        if (rc != 0 || memcmp(work, orig, TILE_BYTES) != 0) {
            fprintf(stderr, "FAIL: heal k=%zu failed (rc=%d)\n", k, rc);
            return 4;
        }
    }

    /* 3. Contiguous 4-byte burst corruption */
    const size_t burst[4] = {4096, 4097, 4098, 4099};
    memcpy(work, orig, TILE_BYTES);
    for (size_t i = 0; i < 4; i++) work[burst[i]] ^= (uint8_t)(0x11u * (i + 1u));
    double tb0 = now_ms();
    int rcb = xvl_heal_at(work, &hdr, burst, 4);
    double burst_ms = now_ms() - tb0;
    if (rcb != 0 || memcmp(work, orig, TILE_BYTES) != 0) {
        fprintf(stderr, "FAIL: burst-4 heal failed (rc=%d)\n", rcb);
        return 5;
    }

    /* 4. Honest failure on >4 corrupted bytes (5th unknown byte not healed) */
    memcpy(work, orig, TILE_BYTES);
    for (size_t i = 0; i < 4; i++) work[offs[i]] ^= xor_pat[i];
    work[12345] ^= 0x01u;
    int rc5 = xvl_heal_at(work, &hdr, offs, 4);
    /* Even if GF(2) solves 4 bytes to hit the same 32-bit CRC, original bytes differ */
    if (rc5 == 0 && memcmp(work, orig, TILE_BYTES) == 0) {
        fprintf(stderr, "FAIL: impossible 5-byte exact recovery\n");
        return 6;
    }

    double seal_mbs = (TILE_BYTES / (1024.0 * 1024.0)) / (seal_ms / 1000.0);
    printf("PASS S6 XENO-VIDEO-LAZARUS: 64 KiB tile seal=%.3f ms (%.1f MiB/s), heal_4scattered=%.3f ms, heal_4burst=%.3f ms, memcmp=0 (PSNR=inf)\n",
           seal_ms, seal_mbs, last_heal_ms, burst_ms);
    free(orig);
    free(work);
    return 0;
}
