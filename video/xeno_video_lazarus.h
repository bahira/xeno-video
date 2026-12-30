/*
 * S6 XENO-VIDEO-LAZARUS: Clean-room CRC32C tile integrity + MITM 4-byte
 * self-healing header for lossless screen-capture tiles.
 *
 * Strictly clean-room (zero MITNC-1.0 code copied).
 * - Header API:
 *     * xvl_inspect_header(): zero-alloc streaming XVL1 header parser.
 *     * xvl_heal_at(): recovers 1..4 corrupted bytes at distinct known offsets
 *       via GF(2)^32 Gaussian elimination over CRC32C syndrome.
 *     * xvl_mitm_4holes_scratch(): freestanding zero-alloc Meet-in-the-Middle
 *       recovery over 4 candidate-indexed multi-byte holes (M <= 256 per hole,
 *       up to 256^4 = 4.29e9 combinations) with homogeneous CRC32C delta and
 *       validation oracle callback (ported from bahira/xeno core/xeno_crc32c_heal.h).
 * - Fails cleanly (-1 / -2) if corruption exceeds recoverable bound.
 */
#ifndef XENO_VIDEO_LAZARUS_H
#define XENO_VIDEO_LAZARUS_H

#include <stdint.h>
#include <stddef.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

#if (defined(__x86_64__) || defined(_M_X64)) && defined(__GNUC__)
#include <nmmintrin.h>
#define XVL_HAVE_X86_SSE42 1
#else
#define XVL_HAVE_X86_SSE42 0
#endif

#define XVL_CRC32C_POLY 0x82F63B78u

static const uint32_t xvl_crc32c_tab[256] = {
    0x00000000u, 0xF26B8303u, 0xE13B70F7u, 0x1350F3F4u, 0xC79A971Fu, 0x35F1141Cu, 0x26A1E7E8u, 0xD4CA64EBu,
    0x8AD958CFu, 0x78B2DBCCu, 0x6BE22838u, 0x9989AB3Bu, 0x4D43CFD0u, 0xBF284CD3u, 0xAC78BF27u, 0x5E133C24u,
    0x105EC76Fu, 0xE235446Cu, 0xF165B798u, 0x030E349Bu, 0xD7C45070u, 0x25AFD373u, 0x36FF2087u, 0xC494A384u,
    0x9A879FA0u, 0x68EC1CA3u, 0x7BBCEF57u, 0x89D76C54u, 0x5D1D08BFu, 0xAF768BBCu, 0xBC267848u, 0x4E4DFB4Bu,
    0x20BD8EDEu, 0xD2D60DDDu, 0xC186FE29u, 0x33ED7D2Au, 0xE72719C1u, 0x154C9AC2u, 0x061C6936u, 0xF477EA35u,
    0xAA64D611u, 0x580F5512u, 0x4B5FA6E6u, 0xB93425E5u, 0x6DFE410Eu, 0x9F95C20Du, 0x8CC531F9u, 0x7EAEB2FAu,
    0x30E349B1u, 0xC288CAB2u, 0xD1D83946u, 0x23B3BA45u, 0xF779DEAEu, 0x05125DADu, 0x1642AE59u, 0xE4292D5Au,
    0xBA3A117Eu, 0x4851927Du, 0x5B016189u, 0xA96AE28Au, 0x7DA08661u, 0x8FCB0562u, 0x9C9BF696u, 0x6EF07595u,
    0x417B1DBCu, 0xB3109EBFu, 0xA0406D4Bu, 0x522BEE48u, 0x86E18AA3u, 0x748A09A0u, 0x67DAFA54u, 0x95B17957u,
    0xCBA24573u, 0x39C9C670u, 0x2A993584u, 0xD8F2B687u, 0x0C38D26Cu, 0xFE53516Fu, 0xED03A29Bu, 0x1F682198u,
    0x5125DAD3u, 0xA34E59D0u, 0xB01EAA24u, 0x42752927u, 0x96BF4DCCu, 0x64D4CECFu, 0x77843D3Bu, 0x85EFBE38u,
    0xDBFC821Cu, 0x2997011Fu, 0x3AC7F2EBu, 0xC8AC71E8u, 0x1C661503u, 0xEE0D9600u, 0xFD5D65F4u, 0x0F36E6F7u,
    0x61C69362u, 0x93AD1061u, 0x80FDE395u, 0x72966096u, 0xA65C047Du, 0x5437877Eu, 0x4767748Au, 0xB50CF789u,
    0xEB1FCBADu, 0x197448AEu, 0x0A24BB5Au, 0xF84F3859u, 0x2C855CB2u, 0xDEEEDFB1u, 0xCDBE2C45u, 0x3FD5AF46u,
    0x7198540Du, 0x83F3D70Eu, 0x90A324FAu, 0x62C8A7F9u, 0xB602C312u, 0x44694011u, 0x5739B3E5u, 0xA55230E6u,
    0xFB410CC2u, 0x092A8FC1u, 0x1A7A7C35u, 0xE811FF36u, 0x3CDB9BDDu, 0xCEB018DEu, 0xDDE0EB2Au, 0x2F8B6829u,
    0x82F63B78u, 0x709DB87Bu, 0x63CD4B8Fu, 0x91A6C88Cu, 0x456CAC67u, 0xB7072F64u, 0xA457DC90u, 0x563C5F93u,
    0x082F63B7u, 0xFA44E0B4u, 0xE9141340u, 0x1B7F9043u, 0xCFB5F4A8u, 0x3DDE77ABu, 0x2E8E845Fu, 0xDCE5075Cu,
    0x92A8FC17u, 0x60C37F14u, 0x73938CE0u, 0x81F80FE3u, 0x55326B08u, 0xA759E80Bu, 0xB4091BFFu, 0x466298FCu,
    0x1871A4D8u, 0xEA1A27DBu, 0xF94AD42Fu, 0x0B21572Cu, 0xDFEB33C7u, 0x2D80B0C4u, 0x3ED04330u, 0xCCBBC033u,
    0xA24BB5A6u, 0x502036A5u, 0x4370C551u, 0xB11B4652u, 0x65D122B9u, 0x97BAA1BAu, 0x84EA524Eu, 0x7681D14Du,
    0x2892ED69u, 0xDAF96E6Au, 0xC9A99D9Eu, 0x3BC21E9Du, 0xEF087A76u, 0x1D63F975u, 0x0E330A81u, 0xFC588982u,
    0xB21572C9u, 0x407EF1CAu, 0x532E023Eu, 0xA145813Du, 0x758FE5D6u, 0x87E466D5u, 0x94B49521u, 0x66DF1622u,
    0x38CC2A06u, 0xCAA7A905u, 0xD9F75AF1u, 0x2B9CD9F2u, 0xFF56BD19u, 0x0D3D3E1Au, 0x1E6DCDEEu, 0xEC064EEDu,
    0xC38D26C4u, 0x31E6A5C7u, 0x22B65633u, 0xD0DDD530u, 0x0417B1DBu, 0xF67C32D8u, 0xE52CC12Cu, 0x1747422Fu,
    0x49547E0Bu, 0xBB3FFD08u, 0xA86F0EFCu, 0x5A048DFFu, 0x8ECEE914u, 0x7CA56A17u, 0x6FF599E3u, 0x9D9E1AE0u,
    0xD3D3E1ABu, 0x21B862A8u, 0x32E8915Cu, 0xC083125Fu, 0x144976B4u, 0xE622F5B7u, 0xF5720643u, 0x07198540u,
    0x590AB964u, 0xAB613A67u, 0xB831C993u, 0x4A5A4A90u, 0x9E902E7Bu, 0x6CFBAD78u, 0x7FAB5E8Cu, 0x8DC0DD8Fu,
    0xE330A81Au, 0x115B2B19u, 0x020BD8EDu, 0xF0605BEEu, 0x24AA3F05u, 0xD6C1BC06u, 0xC5914FF2u, 0x37FACCF1u,
    0x69E9F0D5u, 0x9B8273D6u, 0x88D28022u, 0x7AB90321u, 0xAE7367CAu, 0x5C18E4C9u, 0x4F48173Du, 0xBD23943Eu,
    0xF36E6F75u, 0x0105EC76u, 0x12551F82u, 0xE03E9C81u, 0x34F4F86Au, 0xC69F7B69u, 0xD5CF889Du, 0x27A40B9Eu,
    0x79B737BAu, 0x8BDCB4B9u, 0x988C474Du, 0x6AE7C44Eu, 0xBE2DA0A5u, 0x4C4623A6u, 0x5F16D052u, 0xAD7D5351u,
};

static inline uint32_t xvl_crc32c_sw(const uint8_t *data, size_t len) {
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < len; i++) {
        crc = xvl_crc32c_tab[(crc ^ (uint32_t)data[i]) & 0xFFu] ^ (crc >> 8);
    }
    return ~crc;
}

#if XVL_HAVE_X86_SSE42
__attribute__((target("sse4.2")))
static inline uint32_t xvl_crc32c_hw(const uint8_t *data, size_t len) {
    uint64_t crc = 0xFFFFFFFFULL;
    size_t i = 0;
    while (i + 8u <= len) {
        uint64_t v;
        memcpy(&v, data + i, 8u);
        crc = _mm_crc32_u64(crc, v);
        i += 8u;
    }
    while (i < len) {
        crc = _mm_crc32_u8((uint32_t)crc, data[i]);
        i++;
    }
    return ~(uint32_t)crc;
}
#endif

static inline uint32_t xvl_crc32c(const uint8_t *data, size_t len) {
#if XVL_HAVE_X86_SSE42
    if (__builtin_cpu_supports("sse4.2")) {
        return xvl_crc32c_hw(data, len);
    }
#endif
    return xvl_crc32c_sw(data, len);
}

typedef struct {
    uint32_t magic;      /* 'XVL1' = 0x314C5658u */
    uint32_t tile_len;
    uint32_t crc32c;
} xvl_header_t;

#define XVL_MAGIC 0x314C5658u
#define XVL_HEADER_BYTES 12u
#define XVL_MAX_TILE_BYTES (64u * 1024u * 1024u)

typedef enum {
    XVL_INSPECT_OK = 0,
    XVL_INSPECT_NEED_MORE_BYTES = 1,
    XVL_INSPECT_BAD_MAGIC = -1,
    XVL_INSPECT_BAD_LEN = -2
} xvl_inspect_status_t;

static inline uint32_t xvl_rd32_le(const uint8_t *p) {
    return ((uint32_t)p[0]) |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static inline xvl_inspect_status_t xvl_inspect_header(
    const uint8_t *buf,
    size_t len,
    xvl_header_t *out
) {
    if (!buf || !out) return XVL_INSPECT_BAD_MAGIC;
    if (len < XVL_HEADER_BYTES) return XVL_INSPECT_NEED_MORE_BYTES;
    uint32_t magic = xvl_rd32_le(buf);
    if (magic != XVL_MAGIC) return XVL_INSPECT_BAD_MAGIC;
    uint32_t tile_len = xvl_rd32_le(buf + 4u);
    if (tile_len == 0u || tile_len > XVL_MAX_TILE_BYTES) return XVL_INSPECT_BAD_LEN;
    out->magic = magic;
    out->tile_len = tile_len;
    out->crc32c = xvl_rd32_le(buf + 8u);
    return XVL_INSPECT_OK;
}

static inline void xvl_seal_tile(const uint8_t *tile, uint32_t len, xvl_header_t *hdr) {
    hdr->magic = XVL_MAGIC;
    hdr->tile_len = len;
    hdr->crc32c = xvl_crc32c(tile, len);
}

static inline int xvl_verify_tile(const uint8_t *tile, const xvl_header_t *hdr) {
    if (!tile || !hdr || hdr->magic != XVL_MAGIC) return -1;
    return (xvl_crc32c(tile, hdr->tile_len) == hdr->crc32c) ? 0 : -1;
}

/* Linear GF(2) CRC32C operator for 1 zero-byte step */
static inline uint32_t xvl_crc_step_zero(uint32_t state) {
    for (int b = 0; b < 8; b++) {
        uint32_t mask = -(state & 1u);
        state = (state >> 1) ^ (XVL_CRC32C_POLY & mask);
    }
    return state;
}

static inline uint32_t xvl_crc_delta_byte(uint8_t diff) {
    return xvl_crc_step_zero((uint32_t)diff);
}

/* Advance a CRC32C linear difference state forward by n zero bytes */
static inline uint32_t xvl_crc_advance_zeros(uint32_t state, size_t n_bytes) {
    for (size_t i = 0; i < n_bytes; i++) state = xvl_crc_step_zero(state);
    return state;
}

/* GF(2) matrix-vector multiply helpers for O(log N) zero-byte advancement */
static inline void xvl_gf2_mat_zero_step(uint32_t mat[32]) {
    for (int i = 0; i < 32; i++) mat[i] = xvl_crc_step_zero(1u << i);
}

static inline uint32_t xvl_gf2_mul_vec(const uint32_t mat[32], uint32_t v) {
    uint32_t out = 0;
    while (v) {
        int b = __builtin_ctz(v);
        out ^= mat[b];
        v &= (v - 1u);
    }
    return out;
}

static inline void xvl_gf2_mat_mul(uint32_t out[32], const uint32_t a[32], const uint32_t b[32]) {
    uint32_t tmp[32];
    for (int i = 0; i < 32; i++) tmp[i] = xvl_gf2_mul_vec(a, b[i]);
    memcpy(out, tmp, sizeof(tmp));
}

static inline uint32_t xvl_crc_advance_fast(uint32_t state, size_t n_bytes) {
    uint32_t base[32];
    xvl_gf2_mat_zero_step(base);
    while (n_bytes) {
        if (n_bytes & 1u) state = xvl_gf2_mul_vec(base, state);
        n_bytes >>= 1;
        if (n_bytes) {
            uint32_t sq[32];
            xvl_gf2_mat_mul(sq, base, base);
            memcpy(base, sq, sizeof(sq));
        }
    }
    return state;
}

/*
 * Recover up to 4 corrupted bytes at known offsets[0..k-1] (1 <= k <= 4)
 * using GF(2) Gaussian elimination on the 32x(8*k) CRC32C syndrome matrix.
 * For k <= 4, wait: 8*4 = 32 bits -> exact UNIQUE solution whenever full rank!
 * Returns 0 and repairs tile in-place if exact CRC match is achieved, -1 else.
 */
static inline int xvl_heal_at(
    uint8_t *tile,
    const xvl_header_t *hdr,
    const size_t *offsets,
    size_t k
) {
    if (!tile || !hdr || !offsets || hdr->magic != XVL_MAGIC || k == 0 || k > 4) return -1;
    for (size_t i = 0; i < k; i++) {
        if (offsets[i] >= hdr->tile_len) return -1;
        for (size_t j = i + 1u; j < k; j++) {
            if (offsets[i] == offsets[j]) return -1;
        }
    }
    uint32_t cur = xvl_crc32c(tile, hdr->tile_len);
    uint32_t target = cur ^ hdr->crc32c;
    if (target == 0) return 0; /* already intact */

    size_t n_bits = k * 8;
    uint32_t col_val[32];
    uint32_t mat[32];
    for (size_t i = 0; i < k; i++) {
        size_t tail_zeros = hdr->tile_len - 1u - offsets[i];
        for (int b = 0; b < 8; b++) {
            uint32_t d = xvl_crc_delta_byte((uint8_t)(1u << b));
            uint32_t syn = xvl_crc_advance_fast(d, tail_zeros);
            col_val[i * 8 + b] = syn;
            mat[i * 8 + b] = syn;
        }
    }

    /* Solve sum_j x_j * mat[j] = target over GF(2) using row basis */
    uint32_t basis_row[32] = {0};
    uint32_t basis_mask[32] = {0};
    for (size_t j = 0; j < n_bits; j++) {
        uint32_t v = mat[j];
        uint32_t m = 1u << j;
        for (int bit = 31; bit >= 0; bit--) {
            if (!((v >> bit) & 1u)) continue;
            if (!basis_row[bit]) {
                basis_row[bit] = v;
                basis_mask[bit] = m;
                break;
            }
            v ^= basis_row[bit];
            m ^= basis_mask[bit];
        }
    }
    uint32_t v = target;
    uint32_t sol = 0;
    for (int bit = 31; bit >= 0; bit--) {
        if (!((v >> bit) & 1u)) continue;
        if (!basis_row[bit]) return -1; /* unrecoverable */
        v ^= basis_row[bit];
        sol ^= basis_mask[bit];
    }
    if (v != 0) return -1;

    uint32_t check = 0;
    for (size_t j = 0; j < n_bits; j++) {
        if ((sol >> j) & 1u) {
            check ^= col_val[j];
            tile[offsets[j >> 3]] ^= (uint8_t)(1u << (j & 7u));
        }
    }
    if (check != target || xvl_crc32c(tile, hdr->tile_len) != hdr->crc32c) return -1;
    return 0;
}

#define XVL_MITM_MAX_CANDS 256u
#define XVL_MITM_HASH_BUCKETS 131072u /* power of 2 >= 2 * 65536 */

typedef int (*xvl_oracle_fn)(const uint8_t *tile, size_t len, void *ctx);

/*
 * Return required caller-supplied scratch buffer size in bytes for
 * xvl_mitm_4holes_scratch() with M candidates per hole and hole lengths.
 * Returns 0 on invalid parameters.
 */
static inline size_t xvl_mitm_4holes_scratch_bytes(size_t M, const size_t hole_len[4]) {
    if (M == 0u || M > XVL_MITM_MAX_CANDS || !hole_len) return 0u;
    size_t n_pairs = M * M;
    size_t need = XVL_MITM_HASH_BUCKETS * sizeof(uint32_t);
    need += n_pairs * sizeof(uint32_t); /* keys */
    need += n_pairs * sizeof(uint32_t); /* next */
    need += n_pairs * sizeof(uint16_t); /* pair_id */
    for (int h = 0; h < 4; h++) {
        if (hole_len[h] == 0u) return 0u;
        need += hole_len[h];
    }
    /* Pad for uint32_t alignment of arrays */
    return need + 16u;
}

/*
 * Freestanding zero-alloc Meet-in-the-Middle recovery of 4 candidate-indexed
 * non-overlapping holes (M <= 256 candidates per hole -> up to 256^4 = 4.29e9
 * combinations) matching hdr->crc32c and validated by oracle callback.
 *
 * Returns:
 *   0  on success (tile updated in place, out_choice[0..3] populated)
 *  -1  invalid arguments or insufficient scratch_cap
 *  -2  no candidate quadruplet matched CRC32C + oracle (tile left untouched)
 */
static inline int xvl_mitm_4holes_scratch(
    uint8_t *tile,
    const xvl_header_t *hdr,
    const size_t hole_off[4],
    const size_t hole_len[4],
    const uint8_t *const *cands[4],
    size_t M,
    xvl_oracle_fn oracle,
    void *oracle_ctx,
    size_t out_choice[4],
    void *scratch,
    size_t scratch_cap
) {
    if (!tile || !hdr || hdr->magic != XVL_MAGIC || hdr->tile_len == 0u) return -1;
    if (!hole_off || !hole_len || !cands || !oracle || !out_choice || !scratch) return -1;
    if (M == 0u || M > XVL_MITM_MAX_CANDS) return -1;

    size_t len = (size_t)hdr->tile_len;
    size_t need = xvl_mitm_4holes_scratch_bytes(M, hole_len);
    if (need == 0u || scratch_cap < need) return -1;

    for (int h = 0; h < 4; h++) {
        if (!cands[h] || hole_len[h] == 0u || hole_off[h] > len || hole_len[h] > len - hole_off[h]) {
            return -1;
        }
        for (size_t r = 0; r < M; r++) {
            if (!cands[h][r]) return -1;
        }
        for (int g = h + 1; g < 4; g++) {
            size_t a0 = hole_off[h], a1 = hole_off[h] + hole_len[h];
            size_t b0 = hole_off[g], b1 = hole_off[g] + hole_len[g];
            if (a0 < b1 && b0 < a1) return -1; /* overlapping holes */
        }
    }

    /* Partition aligned caller-supplied scratch buffer (zero heap alloc). */
    size_t n_pairs = M * M;
    uintptr_t addr = (uintptr_t)scratch;
    addr = (addr + 3u) & ~(uintptr_t)3u;
    uint32_t *buckets = (uint32_t *)addr;
    addr += XVL_MITM_HASH_BUCKETS * sizeof(uint32_t);
    uint32_t *keys = (uint32_t *)addr;
    addr += n_pairs * sizeof(uint32_t);
    uint32_t *next = (uint32_t *)addr;
    addr += n_pairs * sizeof(uint32_t);
    uint16_t *pair_id = (uint16_t *)addr;
    addr += n_pairs * sizeof(uint16_t);
    uint8_t *saved_ptr = (uint8_t *)addr;
    uint8_t *saved[4];
    for (int h = 0; h < 4; h++) {
        saved[h] = saved_ptr;
        saved_ptr += hole_len[h];
        memcpy(saved[h], tile + hole_off[h], hole_len[h]);
    }

    uint32_t base_crc = xvl_crc32c(tile, len);
    uint32_t target_delta = base_crc ^ hdr->crc32c;

    /* Precompute 4*M homogeneous CRC32C deltas using O(log d) GF(2) mat pow. */
    uint32_t d[4][XVL_MITM_MAX_CANDS];
    for (int h = 0; h < 4; h++) {
        size_t suffix = len - (hole_off[h] + hole_len[h]);
        uint32_t mat[32];
        xvl_gf2_mat_zero_step(mat);
        size_t p = suffix;
        uint32_t acc[32];
        for (int i = 0; i < 32; i++) acc[i] = 1u << i;
        while (p) {
            if (p & 1u) xvl_gf2_mat_mul(acc, mat, acc);
            p >>= 1;
            if (p) xvl_gf2_mat_mul(mat, mat, mat);
        }
        for (size_t r = 0; r < M; r++) {
            uint32_t s = 0u;
            for (size_t t = 0; t < hole_len[h]; t++) {
                uint8_t diff = (uint8_t)(tile[hole_off[h] + t] ^ cands[h][r][t]);
                s = xvl_crc_step_zero(s ^ (uint32_t)diff);
            }
            d[h][r] = xvl_gf2_mul_vec(acc, s);
        }
    }

    memset(buckets, 0xFF, XVL_MITM_HASH_BUCKETS * sizeof(uint32_t));
    size_t idx = 0u;
    for (size_t r0 = 0; r0 < M; r0++) {
        for (size_t r1 = 0; r1 < M; r1++) {
            uint32_t k = d[0][r0] ^ d[1][r1];
            uint32_t b = (k * 2654435761u) & (XVL_MITM_HASH_BUCKETS - 1u);
            keys[idx] = k;
            pair_id[idx] = (uint16_t)((r0 << 8) | r1);
            next[idx] = buckets[b];
            buckets[b] = (uint32_t)idx;
            idx++;
        }
    }

    for (size_t r2 = 0; r2 < M; r2++) {
        for (size_t r3 = 0; r3 < M; r3++) {
            uint32_t want = target_delta ^ d[2][r2] ^ d[3][r3];
            uint32_t b = (want * 2654435761u) & (XVL_MITM_HASH_BUCKETS - 1u);
            for (uint32_t node = buckets[b]; node != 0xFFFFFFFFu; node = next[node]) {
                if (keys[node] != want) continue;
                size_t r0 = (size_t)(pair_id[node] >> 8);
                size_t r1 = (size_t)(pair_id[node] & 0xFFu);
                memcpy(tile + hole_off[0], cands[0][r0], hole_len[0]);
                memcpy(tile + hole_off[1], cands[1][r1], hole_len[1]);
                memcpy(tile + hole_off[2], cands[2][r2], hole_len[2]);
                memcpy(tile + hole_off[3], cands[3][r3], hole_len[3]);
                if (xvl_crc32c(tile, len) == hdr->crc32c && oracle(tile, len, oracle_ctx)) {
                    out_choice[0] = r0;
                    out_choice[1] = r1;
                    out_choice[2] = r2;
                    out_choice[3] = r3;
                    return 0;
                }
                for (int h = 0; h < 4; h++) {
                    memcpy(tile + hole_off[h], saved[h], hole_len[h]);
                }
            }
        }
    }
    return -2;
}

#ifdef __cplusplus
}
#endif
#endif
