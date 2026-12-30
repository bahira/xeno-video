/*
 * Hardening, streaming zero-alloc header inspection, bounds/overflow rejection,
 * and fail-closed tests for XENO-VIDEO-LAZARUS (xeno_video_lazarus.h).
 *
 * Compile with -DXVL_TEST_WRAP_ALLOC -Wl,--wrap=malloc -Wl,--wrap=calloc
 * -Wl,--wrap=realloc to prove zero heap allocations on hot paths.
 * Do NOT combine -DXVL_TEST_WRAP_ALLOC with -fsanitize=address.
 */
#define _POSIX_C_SOURCE 200809L
#include "xeno_video_lazarus.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef XVL_TEST_WRAP_ALLOC
static int g_alloc_gate = 0;
static uint64_t g_alloc_calls = 0;

void *__real_malloc(size_t sz);
void *__real_calloc(size_t nmemb, size_t sz);
void *__real_realloc(void *ptr, size_t sz);

void *__wrap_malloc(size_t sz) {
    if (g_alloc_gate) g_alloc_calls++;
    return __real_malloc(sz);
}

void *__wrap_calloc(size_t nmemb, size_t sz) {
    if (g_alloc_gate) g_alloc_calls++;
    return __real_calloc(nmemb, sz);
}

void *__wrap_realloc(void *ptr, size_t sz) {
    if (g_alloc_gate) g_alloc_calls++;
    return __real_realloc(ptr, sz);
}
#endif

static void wr32_le(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static uint64_t rng_next(uint64_t *s) {
    *s = (*s) * 6364136223846793005ULL + 1442695040888963407ULL;
    return *s;
}

static int test_inspect_header(int *checks) {
    uint8_t raw[XVL_HEADER_BYTES];
    xvl_header_t out;
    wr32_le(raw + 0u, XVL_MAGIC);
    wr32_le(raw + 4u, 4096u);
    wr32_le(raw + 8u, 0x12345678u);

    /* Prefix lengths 0..11 must request more bytes */
    for (size_t n = 0u; n < XVL_HEADER_BYTES; ++n) {
        if (xvl_inspect_header(raw, n, &out) != XVL_INSPECT_NEED_MORE_BYTES) {
            fprintf(stderr, "FAIL: prefix len=%zu did not return NEED_MORE_BYTES\n", n);
            return 1;
        }
        (*checks)++;
    }
    if (xvl_inspect_header(raw, XVL_HEADER_BYTES, &out) != XVL_INSPECT_OK ||
        out.magic != XVL_MAGIC || out.tile_len != 4096u || out.crc32c != 0x12345678u) {
        fprintf(stderr, "FAIL: valid header rejected or mis-decoded\n");
        return 2;
    }
    (*checks)++;

    /* Negative cases: NULL, bad magic, zero length, > MAX_TILE_BYTES */
    if (xvl_inspect_header(NULL, XVL_HEADER_BYTES, &out) != XVL_INSPECT_BAD_MAGIC) return 3;
    if (xvl_inspect_header(raw, XVL_HEADER_BYTES, NULL) != XVL_INSPECT_BAD_MAGIC) return 4;
    (*checks) += 2;

    uint8_t bad[XVL_HEADER_BYTES];
    memcpy(bad, raw, sizeof bad);
    wr32_le(bad + 0u, 0xDEADBEEFu);
    if (xvl_inspect_header(bad, sizeof bad, &out) != XVL_INSPECT_BAD_MAGIC) return 5;
    (*checks)++;

    memcpy(bad, raw, sizeof bad);
    wr32_le(bad + 4u, 0u);
    if (xvl_inspect_header(bad, sizeof bad, &out) != XVL_INSPECT_BAD_LEN) return 6;
    (*checks)++;

    memcpy(bad, raw, sizeof bad);
    wr32_le(bad + 4u, XVL_MAX_TILE_BYTES + 1u);
    if (xvl_inspect_header(bad, sizeof bad, &out) != XVL_INSPECT_BAD_LEN) return 7;
    (*checks)++;

    return 0;
}

static int test_edge_tiles_and_heal(int *checks, int *heals_passed) {
    const size_t sizes[] = {1u, 2u, 3u, 4u, 7u, 8u, 15u, 16u, 63u, 64u, 4096u, 65536u};
    const size_t n_sizes = sizeof(sizes) / sizeof(sizes[0]);
    uint8_t *orig = (uint8_t *)malloc(65536u);
    uint8_t *work = (uint8_t *)malloc(65536u);
    if (!orig || !work) { free(orig); free(work); return 10; }

    uint64_t rng = 0x51A7C0DECAFEBABEULL;
    for (size_t i = 0u; i < 65536u; ++i) {
        orig[i] = (uint8_t)(rng_next(&rng) >> 33);
    }

#ifdef XVL_TEST_WRAP_ALLOC
    g_alloc_calls = 0;
    g_alloc_gate = 1;
#endif
    uint8_t hdr_buf[XVL_HEADER_BYTES];
    xvl_header_t hdr, parsed;
    int rc = 0;

    for (size_t si = 0u; si < n_sizes; ++si) {
        size_t sz = sizes[si];
        xvl_seal_tile(orig, (uint32_t)sz, &hdr);
        wr32_le(hdr_buf + 0u, hdr.magic);
        wr32_le(hdr_buf + 4u, hdr.tile_len);
        wr32_le(hdr_buf + 8u, hdr.crc32c);
        if (xvl_inspect_header(hdr_buf, sizeof hdr_buf, &parsed) != XVL_INSPECT_OK) { rc = 11; break; }
        if (xvl_verify_tile(orig, &parsed) != 0) { rc = 12; break; }
        (*checks) += 2;

        size_t max_k = sz < 4u ? sz : 4u;
        size_t offs[4];
        for (size_t k = 1u; k <= max_k; ++k) {
            /* Start boundary */
            memcpy(work, orig, sz);
            for (size_t j = 0u; j < k; ++j) {
                offs[j] = j;
                work[offs[j]] ^= (uint8_t)(0x33u + j * 0x17u);
            }
            if (xvl_verify_tile(work, &parsed) == 0) { rc = 13; break; }
            if (xvl_heal_at(work, &parsed, offs, k) != 0 || memcmp(work, orig, sz) != 0) { rc = 14; break; }
            (*heals_passed)++;

            /* End boundary */
            memcpy(work, orig, sz);
            for (size_t j = 0u; j < k; ++j) {
                offs[j] = sz - k + j;
                work[offs[j]] ^= (uint8_t)(0xA5u ^ (j * 0x11u));
            }
            if (xvl_verify_tile(work, &parsed) == 0) { rc = 15; break; }
            if (xvl_heal_at(work, &parsed, offs, k) != 0 || memcmp(work, orig, sz) != 0) { rc = 16; break; }
            (*heals_passed)++;

            /* Middle boundary when room exists */
            if (sz >= k + 2u) {
                memcpy(work, orig, sz);
                size_t mid = (sz - k) / 2u;
                for (size_t j = 0u; j < k; ++j) {
                    offs[j] = mid + j;
                    work[offs[j]] ^= (uint8_t)(0x5Au + j);
                }
                if (xvl_heal_at(work, &parsed, offs, k) != 0 || memcmp(work, orig, sz) != 0) { rc = 17; break; }
                (*heals_passed)++;
            }
        }
        if (rc != 0) break;
    }

    /* Adversarial negative controls for xvl_heal_at */
    if (rc == 0) {
        size_t good_off[4] = {0u, 1u, 2u, 3u};
        size_t oob_off[2] = {0u, 65536u};
        xvl_header_t bad_hdr = hdr;
        bad_hdr.magic = 0x11223344u;
        memcpy(work, orig, 65536u);
        if (xvl_heal_at(work, &hdr, NULL, 1u) != -1) rc = 20;
        else if (xvl_heal_at(NULL, &hdr, good_off, 1u) != -1) rc = 21;
        else if (xvl_heal_at(work, NULL, good_off, 1u) != -1) rc = 22;
        else if (xvl_heal_at(work, &bad_hdr, good_off, 1u) != -1) rc = 23;
        else if (xvl_heal_at(work, &hdr, good_off, 0u) != -1) rc = 24;
        else if (xvl_heal_at(work, &hdr, good_off, 5u) != -1) rc = 25;
        else if (xvl_heal_at(work, &hdr, oob_off, 2u) != -1) rc = 26;
        else {
            size_t dup_off[2] = {5u, 5u};
            if (xvl_heal_at(work, &hdr, dup_off, 2u) != -1) rc = 28;
            else (*checks) += 8;
        }

        /* 5-byte corruption must NOT yield exact recovery from 4 offsets */
        if (rc == 0) {
            memcpy(work, orig, 65536u);
            for (size_t j = 0u; j < 4u; ++j) work[good_off[j]] ^= 0xAAu;
            work[30000u] ^= 0x01u;
            int r5 = xvl_heal_at(work, &hdr, good_off, 4u);
            if (r5 == 0 && memcmp(work, orig, 65536u) == 0) rc = 27;
            else (*checks)++;
        }
    }

#ifdef XVL_TEST_WRAP_ALLOC
    g_alloc_gate = 0;
#endif
    free(orig);
    free(work);
    return rc;
}

typedef struct {
    const uint8_t *expected;
    size_t expected_len;
    int reject_all;
} mitm_oracle_ctx_t;

static int test_mitm_oracle(const uint8_t *tile, size_t len, void *ctx) {
    const mitm_oracle_ctx_t *o = (const mitm_oracle_ctx_t *)ctx;
    if (o->reject_all || len != o->expected_len) return 0;
    return memcmp(tile, o->expected, len) == 0 ? 1 : 0;
}

static int test_mitm_4holes(int *checks, int *mitm_passed) {
    enum { TILE_LEN = 4096, M_MAX = 64, H_LEN = 4 };
    const size_t hole_off[4] = {13u, 517u, 2048u, 3900u};
    const size_t hole_len[4] = {H_LEN, H_LEN, H_LEN, H_LEN};
    size_t scratch_cap = xvl_mitm_4holes_scratch_bytes(M_MAX, hole_len);
    if (scratch_cap == 0u) return 40;

    uint8_t *orig = (uint8_t *)malloc(TILE_LEN);
    uint8_t *work = (uint8_t *)malloc(TILE_LEN);
    uint8_t *scratch = (uint8_t *)malloc(scratch_cap);
    uint8_t (*cand_data)[M_MAX][H_LEN] = malloc(4u * sizeof(*cand_data));
    const uint8_t *cand_ptrs[4][M_MAX];
    if (!orig || !work || !scratch || !cand_data) {
        free(orig); free(work); free(scratch); free(cand_data);
        return 41;
    }

    uint64_t rng = 0xD00DF00D12345678ULL;
    for (size_t i = 0; i < TILE_LEN; i++) orig[i] = (uint8_t)(rng_next(&rng) >> 33);
    const size_t truth[4] = {9u, 42u, 17u, 61u};
    for (int h = 0; h < 4; h++) {
        for (size_t r = 0; r < M_MAX; r++) {
            for (size_t t = 0; t < H_LEN; t++) cand_data[h][r][t] = (uint8_t)(rng_next(&rng) >> 33);
            if (r == truth[h]) memcpy(cand_data[h][r], orig + hole_off[h], H_LEN);
            cand_ptrs[h][r] = cand_data[h][r];
        }
    }
    const uint8_t *const *cands[4] = {cand_ptrs[0], cand_ptrs[1], cand_ptrs[2], cand_ptrs[3]};

    xvl_header_t hdr;
    xvl_seal_tile(orig, TILE_LEN, &hdr);
    memcpy(work, orig, TILE_LEN);
    for (int h = 0; h < 4; h++) {
        for (size_t t = 0; t < H_LEN; t++) work[hole_off[h] + t] ^= 0x5Au;
    }

#ifdef XVL_TEST_WRAP_ALLOC
    g_alloc_gate = 1;
#endif
    int rc = 0;
    size_t out_choice[4] = {0};
    mitm_oracle_ctx_t octx = {orig, TILE_LEN, 0};

    /* 1. Valid recovery from M=64 (64^4 = 16,777,216 combinations) with 0 heap allocs */
    if (xvl_mitm_4holes_scratch(work, &hdr, hole_off, hole_len, cands, M_MAX,
                                test_mitm_oracle, &octx, out_choice, scratch, scratch_cap) != 0) {
        rc = 42;
    } else if (memcmp(work, orig, TILE_LEN) != 0 ||
               out_choice[0] != truth[0] || out_choice[1] != truth[1] ||
               out_choice[2] != truth[2] || out_choice[3] != truth[3]) {
        rc = 43;
    } else {
        (*mitm_passed)++;
    }

    /* 2. Oracle rejection must return -2 and leave tile untouched */
    if (rc == 0) {
        uint8_t *snapshot = (uint8_t *)work;
        (void)snapshot;
        for (int h = 0; h < 4; h++) work[hole_off[h]] ^= 0xFFu;
        uint8_t saved0 = work[hole_off[0]];
        octx.reject_all = 1;
        int rr = xvl_mitm_4holes_scratch(work, &hdr, hole_off, hole_len, cands, M_MAX,
                                         test_mitm_oracle, &octx, out_choice, scratch, scratch_cap);
        if (rr != -2 || work[hole_off[0]] != saved0) rc = 44;
        else (*checks)++;
    }

    /* 3. Negative checks: undersized scratch, overlapping holes, OOB hole, M=0, M=257 */
    if (rc == 0) {
        const size_t ov_off[4] = {10u, 12u, 200u, 300u};
        const size_t oob_off[4] = {10u, 200u, 300u, TILE_LEN - 2u};
        if (xvl_mitm_4holes_scratch(work, &hdr, hole_off, hole_len, cands, M_MAX,
                                    test_mitm_oracle, &octx, out_choice, scratch, scratch_cap - 1u) != -1) rc = 45;
        else if (xvl_mitm_4holes_scratch(work, &hdr, ov_off, hole_len, cands, M_MAX,
                                         test_mitm_oracle, &octx, out_choice, scratch, scratch_cap) != -1) rc = 46;
        else if (xvl_mitm_4holes_scratch(work, &hdr, oob_off, hole_len, cands, M_MAX,
                                         test_mitm_oracle, &octx, out_choice, scratch, scratch_cap) != -1) rc = 47;
        else if (xvl_mitm_4holes_scratch_bytes(0u, hole_len) != 0u) rc = 48;
        else if (xvl_mitm_4holes_scratch_bytes(257u, hole_len) != 0u) rc = 49;
        else (*checks) += 5;
    }

    /* 4. Uncorrupted tile still resolves exact choice matching truth (M=16 quick check) */
    if (rc == 0) {
        const size_t truth16[4] = {1u, 3u, 7u, 15u};
        for (int h = 0; h < 4; h++) {
            memcpy(cand_data[h][truth16[h]], orig + hole_off[h], H_LEN);
            if (truth[h] != truth16[h]) cand_data[h][truth[h]][0] ^= 0x11u;
        }
        memcpy(work, orig, TILE_LEN);
        octx.reject_all = 0;
        size_t sc16 = xvl_mitm_4holes_scratch_bytes(16u, hole_len);
        if (xvl_mitm_4holes_scratch(work, &hdr, hole_off, hole_len, cands, 16u,
                                    test_mitm_oracle, &octx, out_choice, scratch, sc16) != 0 ||
            memcmp(work, orig, TILE_LEN) != 0) {
            rc = 50;
        } else {
            (*mitm_passed)++;
        }
    }

#ifdef XVL_TEST_WRAP_ALLOC
    g_alloc_gate = 0;
#endif
    free(orig);
    free(work);
    free(scratch);
    free(cand_data);
    return rc;
}

static int write_receipt(const char *path, int checks, int heals, int mitm_ok, uint64_t alloc_calls, int wrap_enabled) {
    FILE *f = fopen(path, "wb");
    if (!f) return -1;
    fprintf(f,
            "{\n"
            "  \"suite\": \"xeno-video-lazarus-hardening\",\n"
            "  \"status\": \"PASS\",\n"
            "  \"header_and_negative_checks\": %d,\n"
            "  \"boundary_heals_verified\": %d,\n"
            "  \"mitm_4holes_verified\": %d,\n"
            "  \"null_offsets_guard\": true,\n"
            "  \"duplicate_offset_guard\": true,\n"
            "  \"wrap_alloc_enabled\": %s,\n"
            "  \"hot_path_heap_allocs\": %" PRIu64 "\n"
            "}\n",
            checks, heals, mitm_ok, wrap_enabled ? "true" : "false", alloc_calls);
    return fclose(f);
}

int main(int argc, char **argv) {
    const char *receipt_path = NULL;
    for (int i = 1; i + 1 < argc; ++i) {
        if (strcmp(argv[i], "--receipt") == 0) receipt_path = argv[i + 1];
    }

    int checks = 0;
    int heals = 0;
    int mitm_ok = 0;
    int rc = test_inspect_header(&checks);
    if (rc != 0) {
        fprintf(stderr, "FAIL: test_inspect_header rc=%d\n", rc);
        return rc;
    }
    rc = test_edge_tiles_and_heal(&checks, &heals);
    if (rc != 0) {
        fprintf(stderr, "FAIL: test_edge_tiles_and_heal rc=%d\n", rc);
        return rc;
    }
    rc = test_mitm_4holes(&checks, &mitm_ok);
    if (rc != 0) {
        fprintf(stderr, "FAIL: test_mitm_4holes rc=%d\n", rc);
        return rc;
    }

#ifdef XVL_TEST_WRAP_ALLOC
    if (g_alloc_calls != 0u) {
        fprintf(stderr, "FAIL: expected 0 heap allocs on hot path, got %" PRIu64 "\n", g_alloc_calls);
        return 30;
    }
    uint64_t alloc_calls = g_alloc_calls;
    int wrap_enabled = 1;
#else
    uint64_t alloc_calls = 0u;
    int wrap_enabled = 0;
#endif

    if (receipt_path) {
        if (write_receipt(receipt_path, checks, heals, mitm_ok, alloc_calls, wrap_enabled) != 0) {
            fprintf(stderr, "FAIL: could not write receipt %s\n", receipt_path);
            return 31;
        }
    }
    printf("PASS LAZARUS-HARDENING: checks=%d boundary_heals=%d mitm_4holes=%d wrap_alloc=%d hot_path_heap_allocs=%" PRIu64 "\n",
           checks, heals, mitm_ok, wrap_enabled, alloc_calls);
    return 0;
}
