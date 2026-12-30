/*
 * xeno_tans11.h — Portable ISO C99 zero-aware 11-bit 5-lane GPR-only tANS codec.
 *
 * Adapted cleanly from the XENO storage tier (bahira/xeno core/bf16/xeno_tans11_storage.c
 * and bahira/xeno-zcomp xt_tans.h) for general byte streams (e.g. LZ77 output).
 *
 * Properties:
 *   - 100% pure ISO C99 GPR integer ops (zero AVX2/BMI2/NEON/FPU/libm/stdlib deps).
 *   - Zero-aware symbol table: only present symbols are serialized.
 *   - Exact arbitrary-length tail handling (any N >= 1, no N%8 or N%5 truncation bug).
 *   - Strict fail-closed decoder: validates header, symbol table (sum == 2048,
 *     no duplicates), state bounds, final all-zero state check, and stream length.
 *
 * Wire format (little-endian):
 *   Constant byte (n_syms == 1):
 *     [0] 0xFF | [1] sym
 *   tANS-11 5-lane (n_syms in 2..256):
 *     [0] 0x01 | [1] n_syms_m1
 *     n_syms * 3 bytes: [sym:1][freq_lo:1][freq_hi:1]
 *     5 * 2 bytes: init_state[0..4] (each in 0..2047)
 *     1 byte: init_bpos (0..7)
 *     4 bytes: stream_len (u32 LE)
 *     stream_len bytes: MSB-first packed bitstream (no guard trailer required)
 */
#ifndef XENO_TANS11_H
#define XENO_TANS11_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define XT11_LOG    11u
#define XT11_L      (1u << XT11_LOG) /* 2048 */
#define XT11_MASK   (XT11_L - 1u)    /* 2047 */
#define XT11_SPREAD 1283u            /* odd -> gcd(1283, 2048) == 1 */
#define XT11_LANES  5u

static inline int xt11_bitlen32(uint32_t v) {
    int n = 0;
    while (v) {
        n++;
        v >>= 1;
    }
    return n;
}

static inline void xt11_put16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static inline uint16_t xt11_get16(const uint8_t *p) {
    return (uint16_t)p[0] | (uint16_t)((uint16_t)p[1] << 8);
}

static inline void xt11_put32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static inline uint32_t xt11_get32(const uint8_t *p) {
    return (uint32_t)p[0] |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static inline uint64_t xt11_load_be64_safe(const uint8_t *stream, size_t stream_len, size_t byte_pos) {
    if (byte_pos + 8u <= stream_len) {
        const uint8_t *p = stream + byte_pos;
        return ((uint64_t)p[0] << 56) | ((uint64_t)p[1] << 48) |
               ((uint64_t)p[2] << 40) | ((uint64_t)p[3] << 32) |
               ((uint64_t)p[4] << 24) | ((uint64_t)p[5] << 16) |
               ((uint64_t)p[6] << 8)  | ((uint64_t)p[7]);
    }
    uint64_t w = 0u;
    if (byte_pos < stream_len) {
        size_t avail = stream_len - byte_pos;
        for (size_t k = 0; k < avail; k++) {
            w |= (uint64_t)stream[byte_pos + k] << (56u - 8u * (unsigned)k);
        }
    }
    return w;
}

static inline void xt11_norm_freq(const uint32_t counts[256], uint16_t norm[256]) {
    uint64_t total = 0u;
    for (int s = 0; s < 256; s++) total += counts[s];
    if (total == 0u) {
        memset(norm, 0, 256u * sizeof(uint16_t));
        norm[0] = (uint16_t)XT11_L;
        return;
    }
    int rem = (int)XT11_L;
    for (int s = 0; s < 256; s++) {
        if (counts[s] == 0u) {
            norm[s] = 0u;
        } else {
            uint32_t f = (uint32_t)(((uint64_t)counts[s] * (uint64_t)XT11_L) / total);
            if (f == 0u) f = 1u;
            norm[s] = (uint16_t)f;
            rem -= (int)f;
        }
    }
    while (rem > 0) {
        int best = -1;
        for (int s = 0; s < 256; s++) {
            if (counts[s] != 0u &&
                (best < 0 || (uint64_t)counts[s] * (uint64_t)norm[best] >
                             (uint64_t)counts[best] * (uint64_t)norm[s])) {
                best = s;
            }
        }
        norm[best]++;
        rem--;
    }
    while (rem < 0) {
        int best = -1;
        for (int s = 0; s < 256; s++) {
            if (norm[s] > 1u && (best < 0 || norm[s] > norm[best])) {
                best = s;
            }
        }
        norm[best]--;
        rem++;
    }
}

/*
 * Compress src[0..n-1] into dst[0..cap-1] using rev_scratch[0..rev_cap-1]
 * (rev_cap >= n * 2 + 32 recommended).
 * Returns compressed length > 0, or 0 if output would not fit or invalid args.
 */
static inline size_t xt11_compress(
    const uint8_t *src,
    size_t n,
    uint8_t *dst,
    size_t cap,
    uint8_t *rev_scratch,
    size_t rev_cap
) {
    if (!src || !dst || !rev_scratch || n == 0u || cap < 2u || rev_cap < 16u) return 0u;

    uint32_t counts[256];
    memset(counts, 0, sizeof(counts));
    for (size_t i = 0; i < n; i++) counts[src[i]]++;

    uint16_t norm[256];
    xt11_norm_freq(counts, norm);

    uint32_t n_syms = 0u;
    for (int s = 0; s < 256; s++) {
        if (norm[s] != 0u) n_syms++;
    }
    if (n_syms == 1u) {
        dst[0] = 0xFFu;
        dst[1] = src[0];
        return 2u;
    }

    size_t hdr_len = 2u + (size_t)n_syms * 3u + 15u; /* 5*u16 + u8 + u32 */
    if (hdr_len >= cap) return 0u;

    uint8_t spread[XT11_L];
    uint32_t pos = 0u;
    for (int s = 0; s < 256; s++) {
        for (uint16_t k = 0; k < norm[s]; k++) {
            spread[pos] = (uint8_t)s;
            pos = (pos + XT11_SPREAD) & XT11_MASK;
        }
    }

    uint32_t cum[256], ns[256], sym_max_nb[256];
    uint32_t thresh[256];
    uint32_t tot = 0u;
    for (int s = 0; s < 256; s++) {
        cum[s] = tot;
        tot += norm[s];
        ns[s] = norm[s];
        if (norm[s] != 0u) {
            uint32_t m = XT11_LOG - (uint32_t)(xt11_bitlen32(norm[s]) - 1);
            sym_max_nb[s] = m;
            thresh[s] = (uint32_t)norm[s] << m;
        } else {
            sym_max_nb[s] = 0u;
            thresh[s] = 0u;
        }
    }

    uint16_t enc_t[XT11_L];
    for (uint32_t i = 0; i < XT11_L; i++) {
        uint8_t s = spread[i];
        enc_t[cum[s] + (ns[s]++ - norm[s])] = (uint16_t)(XT11_L + i);
    }

    uint32_t st[XT11_LANES] = {XT11_L, XT11_L, XT11_L, XT11_L, XT11_L};
    uint64_t bb = 0u;
    unsigned bc = 0u;
    size_t rp = 0u;

    for (size_t i = n; i > 0u; i--) {
        size_t idx = i - 1u;
        size_t lane = idx % XT11_LANES;
        uint8_t s = src[idx];
        uint32_t x = st[lane];
        uint32_t nb = sym_max_nb[s];
        if (x < thresh[s]) nb--;
        uint32_t low = nb ? (x & ((1u << nb) - 1u)) : 0u;
        bb |= ((uint64_t)low) << bc;
        bc += nb;
        while (bc >= 8u) {
            if (rp >= rev_cap) return 0u;
            rev_scratch[rp++] = (uint8_t)(bb & 0xFFu);
            bb >>= 8;
            bc -= 8u;
        }
        st[lane] = enc_t[cum[s] + ((x >> nb) - norm[s])];
    }

    uint8_t init_bpos = 0u;
    size_t lead = 0u;
    if (bc > 0u) {
        init_bpos = (uint8_t)(8u - bc);
        lead = 1u;
    }
    size_t stream_len = lead + rp;
    if (hdr_len + stream_len > cap || stream_len > 0xFFFFFFFFu) return 0u;

    size_t hp = 0u;
    dst[hp++] = 0x01u;
    dst[hp++] = (uint8_t)(n_syms - 1u);
    for (int s = 0; s < 256; s++) {
        if (norm[s] != 0u) {
            dst[hp++] = (uint8_t)s;
            xt11_put16(dst + hp, norm[s]);
            hp += 2u;
        }
    }
    for (size_t l = 0; l < XT11_LANES; l++) {
        xt11_put16(dst + hp, (uint16_t)(st[l] - XT11_L));
        hp += 2u;
    }
    dst[hp++] = init_bpos;
    xt11_put32(dst + hp, (uint32_t)stream_len);
    hp += 4u;

    if (lead) {
        dst[hp++] = (uint8_t)(bb & 0xFFu);
    }
    for (size_t k = 0; k < rp; k++) {
        dst[hp + k] = rev_scratch[rp - 1u - k];
    }
    return hp + rp;
}

/*
 * Decompress src[0..src_len-1] into dst[0..dst_len-1].
 * Returns 0 on exact verified success, -1 on any malformed/corrupt input.
 */
static inline int xt11_decompress(
    const uint8_t *src,
    size_t src_len,
    uint8_t *dst,
    size_t dst_len
) {
    if (!src || !dst || src_len < 2u || dst_len == 0u) return -1;
    if (src[0] == 0xFFu) {
        if (src_len != 2u) return -1;
        memset(dst, src[1], dst_len);
        return 0;
    }
    if (src[0] != 0x01u) return -1;

    uint32_t n_syms = (uint32_t)src[1] + 1u;
    if (n_syms < 2u) return -1;
    size_t hdr_len = 2u + (size_t)n_syms * 3u + 15u;
    if (src_len < hdr_len) return -1;

    uint16_t norm[256];
    uint8_t seen[256];
    memset(norm, 0, sizeof(norm));
    memset(seen, 0, sizeof(seen));

    size_t hp = 2u;
    uint32_t freq_sum = 0u;
    for (uint32_t k = 0; k < n_syms; k++) {
        uint8_t sym = src[hp++];
        uint16_t f = xt11_get16(src + hp);
        hp += 2u;
        if (seen[sym] || f == 0u) return -1;
        seen[sym] = 1u;
        norm[sym] = f;
        freq_sum += f;
    }
    if (freq_sum != XT11_L) return -1;

    uint32_t st[XT11_LANES];
    for (size_t l = 0; l < XT11_LANES; l++) {
        st[l] = (uint32_t)xt11_get16(src + hp);
        hp += 2u;
        if (st[l] >= XT11_L) return -1;
    }
    uint32_t bit_off = (uint32_t)src[hp++];
    if (bit_off > 7u) return -1;
    uint32_t stream_len = xt11_get32(src + hp);
    hp += 4u;
    if ((size_t)stream_len != src_len - hp) return -1;

    uint8_t spread[XT11_L];
    uint32_t pos = 0u;
    for (int s = 0; s < 256; s++) {
        for (uint16_t k = 0; k < norm[s]; k++) {
            spread[pos] = (uint8_t)s;
            pos = (pos + XT11_SPREAD) & XT11_MASK;
        }
    }

    uint32_t ns[256];
    uint32_t dt[XT11_L];
    for (int s = 0; s < 256; s++) ns[s] = norm[s];
    for (uint32_t i = 0; i < XT11_L; i++) {
        uint8_t s = spread[i];
        uint32_t sub = ns[s]++;
        uint32_t nb = XT11_LOG - (uint32_t)(xt11_bitlen32(sub) - 1);
        uint32_t base = (sub << nb) - XT11_L;
        dt[i] = (base << 16) | (nb << 8) | (uint32_t)s;
    }

    const uint8_t *stream = src + hp;
    size_t byte_pos = 0u;
    size_t full_steps = dst_len / XT11_LANES;
    size_t out_i = 0u;

    for (size_t step = 0; step < full_steps; step++) {
        uint64_t win = xt11_load_be64_safe(stream, (size_t)stream_len, byte_pos);
        for (size_t l = 0; l < XT11_LANES; l++) {
            uint32_t e = dt[st[l]];
            uint32_t nb = (e >> 8) & 0xFFu;
            dst[out_i++] = (uint8_t)(e & 0xFFu);
            uint32_t b = nb ? (uint32_t)((win << bit_off) >> (64u - nb)) : 0u;
            bit_off += nb;
            st[l] = (e >> 16) + b;
            if (st[l] >= XT11_L) return -1;
        }
        byte_pos += (size_t)(bit_off >> 3);
        bit_off &= 7u;
        if (byte_pos > (size_t)stream_len) return -1;
    }

    size_t rem = dst_len - full_steps * XT11_LANES;
    if (rem > 0u) {
        uint64_t win = xt11_load_be64_safe(stream, (size_t)stream_len, byte_pos);
        for (size_t l = 0; l < rem; l++) {
            uint32_t e = dt[st[l]];
            uint32_t nb = (e >> 8) & 0xFFu;
            dst[out_i++] = (uint8_t)(e & 0xFFu);
            uint32_t b = nb ? (uint32_t)((win << bit_off) >> (64u - nb)) : 0u;
            bit_off += nb;
            st[l] = (e >> 16) + b;
            if (st[l] >= XT11_L) return -1;
        }
        byte_pos += (size_t)(bit_off >> 3);
        bit_off &= 7u;
        if (byte_pos > (size_t)stream_len) return -1;
    }

    /* Encoder initialized all 5 lanes to XT11_L (offset 0) and must drain the stream exactly. */
    for (size_t l = 0; l < XT11_LANES; l++) {
        if (st[l] != 0u) return -1;
    }
    if (bit_off != 0u) {
        if (byte_pos + 1u != (size_t)stream_len) return -1;
        /* Trailing padding bits must be zero. */
        uint8_t rem_mask = (uint8_t)((1u << (8u - bit_off)) - 1u);
        if ((stream[byte_pos] & rem_mask) != 0u) return -1;
    } else if (byte_pos != (size_t)stream_len) {
        return -1;
    }
    return 0;
}

#endif /* XENO_TANS11_H */
