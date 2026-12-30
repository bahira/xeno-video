/*
 * xeno_wasm_decoder.c — Pure freestanding zero-import wasm32 module for
 * decoding .xv v2 packets (types 2, 3, 5, 6, 7, 8, 9) and XVL1 CRC32C
 * verification / GF(2)^32 1..4-byte self-healing.
 *
 * Reuses video/xeno_tans11.h and video/xeno_video_lazarus.h directly with zero
 * libc, zero libm, zero WASI imports, and zero malloc.
 */
#include <stddef.h>
#include <stdint.h>

void *memcpy(void *dst, const void *src, size_t n) {
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    for (size_t i = 0; i < n; i++) d[i] = s[i];
    return dst;
}

void *memmove(void *dst, const void *src, size_t n) {
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    if (d < s) {
        for (size_t i = 0; i < n; i++) d[i] = s[i];
    } else if (d > s) {
        for (size_t i = n; i > 0u; i--) d[i - 1u] = s[i - 1u];
    }
    return dst;
}

void *memset(void *dst, int c, size_t n) {
    uint8_t *d = (uint8_t *)dst;
    uint8_t v = (uint8_t)c;
    for (size_t i = 0; i < n; i++) d[i] = v;
    return dst;
}

int memcmp(const void *a, const void *b, size_t n) {
    const uint8_t *pa = (const uint8_t *)a;
    const uint8_t *pb = (const uint8_t *)b;
    for (size_t i = 0; i < n; i++) {
        if (pa[i] != pb[i]) return (int)pa[i] - (int)pb[i];
    }
    return 0;
}

#include "xeno_tans11.h"
#include "xeno_video_lazarus.h"

#define W_EXPORT __attribute__((visibility("default")))

static inline uint16_t w_get16(const uint8_t *p) {
    return (uint16_t)p[0] | (uint16_t)((uint16_t)p[1] << 8);
}

static inline uint32_t w_get32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static int w_raw_checked(int w, int h, size_t *out_raw) {
    if (w <= 0 || h <= 0 || w > 16384 || h > 16384) return 0;
    size_t raw = (size_t)w * (size_t)h * 3u;
    if (raw == 0u || raw > 0x7FFFFFFFu) return 0;
    *out_raw = raw;
    return 1;
}

static void w_subgreen_med_inv(const uint8_t *res, uint32_t w, uint32_t h, uint8_t *rgb) {
    size_t stride = (size_t)w * 3u;
    for (uint32_t y = 0; y < h; y++) {
        for (uint32_t x = 0; x < w; x++) {
            size_t o = (size_t)y * stride + (size_t)x * 3u;
            uint8_t sg[3];
            for (int c = 0; c < 3; c++) {
                uint8_t pred = 0u;
                if (x > 0u && y > 0u) {
                    size_t ol = o - 3u, ob = o - stride, otl = ob - 3u;
                    int a = c == 0 ? (uint8_t)(rgb[ol] - rgb[ol + 1u])
                          : (c == 1 ? rgb[ol + 1u] : (uint8_t)(rgb[ol + 2u] - rgb[ol + 1u]));
                    int b = c == 0 ? (uint8_t)(rgb[ob] - rgb[ob + 1u])
                          : (c == 1 ? rgb[ob + 1u] : (uint8_t)(rgb[ob + 2u] - rgb[ob + 1u]));
                    int d = c == 0 ? (uint8_t)(rgb[otl] - rgb[otl + 1u])
                          : (c == 1 ? rgb[otl + 1u] : (uint8_t)(rgb[otl + 2u] - rgb[otl + 1u]));
                    int mx = a > b ? a : b, mn = a < b ? a : b;
                    pred = (uint8_t)(d >= mx ? mn : (d <= mn ? mx : a + b - d));
                } else if (x > 0u) {
                    size_t ol = o - 3u;
                    pred = c == 0 ? (uint8_t)(rgb[ol] - rgb[ol + 1u])
                         : (c == 1 ? rgb[ol + 1u] : (uint8_t)(rgb[ol + 2u] - rgb[ol + 1u]));
                } else if (y > 0u) {
                    size_t ob = o - stride;
                    pred = c == 0 ? (uint8_t)(rgb[ob] - rgb[ob + 1u])
                         : (c == 1 ? rgb[ob + 1u] : (uint8_t)(rgb[ob + 2u] - rgb[ob + 1u]));
                }
                sg[c] = (uint8_t)(res[o + (size_t)c] + pred);
            }
            uint8_t g = sg[1];
            rgb[o] = (uint8_t)(sg[0] + g);
            rgb[o + 1u] = g;
            rgb[o + 2u] = (uint8_t)(sg[2] + g);
        }
    }
}

static int w_lz_decompress(const uint8_t *src, size_t src_len, uint8_t *dst, size_t dst_len) {
    size_t ip = 0u, op = 0u;
    while (ip < src_len) {
        uint8_t tok = src[ip++];
        size_t lit_len = (size_t)(tok >> 4);
        if (lit_len == 15u) {
            uint8_t s;
            do {
                if (ip >= src_len) return -1;
                s = src[ip++];
                if (lit_len > dst_len - op) return -1;
                lit_len += s;
            } while (s == 255u);
        }
        if (lit_len > src_len - ip || lit_len > dst_len - op) return -1;
        if (lit_len) {
            memcpy(dst + op, src + ip, lit_len);
            ip += lit_len;
            op += lit_len;
        }
        if (ip == src_len) break;
        if (src_len - ip < 2u) return -1;
        size_t dist = (size_t)w_get16(src + ip);
        ip += 2u;
        if (dist == 0u || dist > op) return -1;
        size_t mlen = (size_t)(tok & 0x0Fu);
        if (mlen == 15u) {
            uint8_t s;
            do {
                if (ip >= src_len) return -1;
                s = src[ip++];
                if (mlen > dst_len - op) return -1;
                mlen += s;
            } while (s == 255u);
        }
        if (mlen > dst_len - op || 4u > (dst_len - op) - mlen) return -1;
        mlen += 4u;
        for (size_t i = 0; i < mlen; i++) dst[op + i] = dst[op - dist + i];
        op += mlen;
    }
    return (op == dst_len) ? 0 : -1;
}

W_EXPORT uint32_t xv_wasm_abi_version(void) {
    return 210u;
}

W_EXPORT uint32_t xv_wasm_crc32c(const uint8_t *data, uint32_t len) {
    return xvl_crc32c_sw(data, (size_t)len);
}

W_EXPORT int xv_wasm_heal_at(uint8_t *tile, uint32_t tile_len, uint32_t stored_crc,
                             const uint32_t *offs32, uint32_t k) {
    if (!tile || !offs32 || k == 0u || k > 4u) return -1;
    size_t offs[4];
    for (uint32_t i = 0; i < k; i++) offs[i] = (size_t)offs32[i];
    xvl_header_t hdr = {XVL_MAGIC, tile_len, stored_crc};
    return xvl_heal_at(tile, &hdr, offs, (size_t)k);
}

/*
 * Decode .xv v2 packet (types 2=raw, 3=skip, 5=I-LZ, 6=P-LZ, 7=I-LZT, 8=P-LZT, 9=P-SCRL).
 * Caller supplies `scratch` of at least `w * h * 3 * 2 + 128` bytes.
 * Returns 0 on success, negative error code on invalid/unsupported packet.
 */
W_EXPORT int xv_wasm_decode_frame(const uint8_t *in, uint32_t len, int w, int h,
                                  const uint8_t *prev, uint8_t *rgb,
                                  uint8_t *scratch, uint32_t scratch_cap) {
    size_t raw = 0u;
    if (!in || len < 5u || !rgb || !scratch || !w_raw_checked(w, h, &raw)) return -1;
    uint8_t type = in[0];
    uint32_t psz = w_get32(in + 1u);
    if ((uint64_t)psz + 5ULL > (uint64_t)len) return -1;

    if (type == 3u) {
        if (!prev) return -1;
        memcpy(rgb, prev, raw);
        return 0;
    }
    if (type == 2u) {
        if (psz != raw) return -1;
        memcpy(rgb, in + 5u, raw);
        return 0;
    }
    if (type == 5u || type == 6u) {
        if (psz < 12u || (size_t)scratch_cap < raw) return -1;
        uint32_t bw = w_get32(in + 5u), bh = w_get32(in + 9u), lz_len = w_get32(in + 13u);
        if (bw != (uint32_t)w || bh != (uint32_t)h || (uint64_t)lz_len + 12ULL != (uint64_t)psz) return -1;
        if (type == 6u && !prev) return -1;
        if (w_lz_decompress(in + 17u, lz_len, scratch, raw) != 0) return -1;
        w_subgreen_med_inv(scratch, (uint32_t)w, (uint32_t)h, rgb);
        if (type == 6u) {
            for (size_t i = 0; i < raw; i++) rgb[i] = (uint8_t)(rgb[i] + prev[i]);
        }
        return 0;
    }
    if (type == 7u || type == 8u) {
        if (psz < 16u) return -1;
        uint32_t bw = w_get32(in + 5u), bh = w_get32(in + 9u);
        uint32_t lz_len = w_get32(in + 13u), t_len = w_get32(in + 17u);
        if (bw != (uint32_t)w || bh != (uint32_t)h) return -1;
        if ((uint64_t)t_len + 16ULL != (uint64_t)psz) return -1;
        if (lz_len == 0u || (size_t)lz_len > raw + 128u) return -1;
        if (type == 8u && !prev) return -1;
        if ((size_t)scratch_cap < raw + (size_t)lz_len) return -1;
        uint8_t *res = scratch;
        uint8_t *alt = scratch + raw;
        if (xt11_decompress(in + 21u, (size_t)t_len, alt, (size_t)lz_len) != 0) return -1;
        if (w_lz_decompress(alt, (size_t)lz_len, res, raw) != 0) return -1;
        w_subgreen_med_inv(res, (uint32_t)w, (uint32_t)h, rgb);
        if (type == 8u) {
            for (size_t i = 0; i < raw; i++) rgb[i] = (uint8_t)(rgb[i] + prev[i]);
        }
        return 0;
    }
    if (type == 9u) {
        if (psz < 20u || !prev) return -1;
        uint32_t bw = w_get32(in + 5u), bh = w_get32(in + 9u);
        uint32_t dy_u = w_get32(in + 13u);
        int32_t dy;
        memcpy(&dy, &dy_u, 4u);
        uint32_t lz_len = w_get32(in + 17u), t_len = w_get32(in + 21u);
        if (bw != (uint32_t)w || bh != (uint32_t)h) return -1;
        if (dy == 0 || (int64_t)dy <= -(int64_t)h || (int64_t)dy >= (int64_t)h) return -1;
        if ((uint64_t)t_len + 20ULL != (uint64_t)psz) return -1;
        if (lz_len == 0u || (size_t)lz_len > raw + 128u) return -1;
        if ((size_t)scratch_cap < raw + (size_t)lz_len) return -1;
        uint8_t *res = scratch;
        uint8_t *alt = scratch + raw;
        if (xt11_decompress(in + 25u, (size_t)t_len, alt, (size_t)lz_len) != 0) return -1;
        if (w_lz_decompress(alt, (size_t)lz_len, res, raw) != 0) return -1;
        w_subgreen_med_inv(res, (uint32_t)w, (uint32_t)h, rgb);
        size_t stride = (size_t)w * 3u;
        for (int y = 0; y < h; y++) {
            int64_t sy = (int64_t)y + (int64_t)dy;
            if (sy >= 0 && sy < (int64_t)h) {
                uint8_t *dst = rgb + (size_t)y * stride;
                const uint8_t *prow = prev + (size_t)sy * stride;
                for (size_t x = 0; x < stride; x++) dst[x] = (uint8_t)(dst[x] + prow[x]);
            }
        }
        return 0;
    }
    return -2; /* unsupported legacy Mode 3 / type 0,1,4 in minimal wasm32 decoder */
}
