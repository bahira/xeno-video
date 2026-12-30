/*
 * XENO-VID — codec vidéo SANS PERTE (RGB24), intra + prédiction temporelle.
 * Réutilise le pipeline Mode 3 de XENO-2765-C : SubGreen + MED 2D + tANS 8 voies.
 * v2 ajoute un contexte réentrant (xv_ctx) et les trames LZ77 rapide (types 5/6)
 * sans dépendance externe pour les captures d'écran UI/texte répétitives.
 *
 * Format de trame (little-endian) :
 *   u8  type     0=I (Mode 3), 1=P (Mode 3 delta), 2=raw, 3=skip,
 *                5=I-LZ (SubGreen+MED+LZ77), 6=P-LZ (delta+SubGreen+MED+LZ77),
 *                7=I-LZT (SubGreen+MED+LZ77+tANS11), 8=P-LZT (delta+SubGreen+MED+LZ77+tANS11),
 *                9=P-SCRL (1D vertical scroll delta+SubGreen+MED+LZ77+tANS11)
 *   u32 taille   taille du payload
 *   payload      blob Mode 3 (I/P), w*h*3 octets bruts (raw),
 *                [u32 w][u32 h][u32 lz_len][lz_bytes] (I-LZ/P-LZ),
 *                [u32 w][u32 h][u32 lz_len][u32 t_len][tans11_bytes] (I-LZT/P-LZT), ou
 *                [u32 w][u32 h][i32 dy][u32 lz_len][u32 t_len][tans11_bytes] (P-SCRL)
 *
 * Type 4 (produit par player.py, pas par xv_encode_frame) : trame P "plane"
 *   u8  type = 4 | u32 c | c octets = plan MED compressé par xv_compress_plane
 *
 * API v1 (DLL, rétrocompatible) :
 *   int xv_encode_frame(rgb, w, h, prev, out, cap)   -> taille écrite, -1 si erreur
 *   int xv_decode_frame(in, len, w, h, prev, rgb)    -> 0 ok, -1 erreur
 *   int xv_max_frame(w, h)
 *   int xv_compress_plane(plane, w, h, out, cap)
 *   int xv_decompress_plane(in, len, w, h, plane)
 *
 * API v2 (réentrante, zéro état global partagé) :
 *   xv_ctx *xv_ctx_create(void)
 *   void    xv_ctx_destroy(xv_ctx *ctx)
 *   int     xv_encode_frame_ctx(ctx, rgb, w, h, prev, out, cap)
 *   int     xv_encode_frame_v2_ctx(ctx, rgb, w, h, prev, out, cap)
 *   int     xv_decode_frame_ctx(ctx, in, len, w, h, prev, rgb)
 */
#define main xeno_self_main
#include "xeno_full_suite.c"
#undef main

#include "xeno_tans11.h"

#include <limits.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#define XV_EXPORT __declspec(dllexport)
#else
#define XV_EXPORT
#endif

#define XV_LZ_HASH_BITS 14
#define XV_LZ_HASH_SIZE (1u << XV_LZ_HASH_BITS)
#define XV_LZ_MIN_MATCH 4u
#define XV_LZ_MAX_DIST  65535u

typedef struct xv_ctx {
    uint8_t *delta;
    size_t   delta_cap;
    uint8_t *res;
    size_t   res_cap;
    uint8_t *work;
    size_t   work_cap;
    uint8_t *pad;
    size_t   pad_cap;
    uint8_t *alt;
    size_t   alt_cap;
    uint8_t *tans_buf;
    size_t   tans_buf_cap;
    uint8_t *tans_rev;
    size_t   tans_rev_cap;
    uint8_t *scrl_delta;
    size_t   scrl_delta_cap;
    uint8_t *scrl_meta;
    size_t   scrl_meta_cap;
    int32_t  ht[XV_LZ_HASH_SIZE];
} xv_ctx;

static xv_ctx g_default_ctx;

static int xv_grow(uint8_t **p, size_t *cap, size_t need) {
    if (*cap >= need) return 1;
    uint8_t *q = (uint8_t *)realloc(*p, need);
    if (!q) return 0;
    *p = q;
    *cap = need;
    return 1;
}

static inline int xv_raw_bytes_checked(int w, int h, size_t *out_raw) {
    if (w <= 0 || h <= 0 || !out_raw) return 0;
    size_t sw = (size_t)w, sh = (size_t)h;
    if (sw > SIZE_MAX / sh) return 0;
    size_t npix = sw * sh;
    if (npix > (SIZE_MAX - 65536u) / 14u) return 0;
    *out_raw = npix * 3u;
    return 1;
}

static inline int xv_validate_tans10_stream(const uint8_t *p, uint32_t len) {
    if (!p || len < 2u) return 0;
    if (p[0] == 0xFFu) return 1;
    if (p[0] != 0x01u) return 0;
    uint32_t n_syms = (uint32_t)p[1] + 1u;
    uint64_t hdr = 2ULL + (uint64_t)n_syms * 3ULL + 48ULL;
    if (hdr > (uint64_t)len) return 0;
    uint8_t seen[256];
    memset(seen, 0, sizeof(seen));
    uint32_t sum = 0u;
    size_t pos = 2u;
    for (uint32_t k = 0; k < n_syms; k++) {
        uint8_t sym = p[pos++];
        uint32_t f = (uint32_t)p[pos] | ((uint32_t)p[pos + 1u] << 8);
        pos += 2u;
        if (seen[sym] || f == 0u) return 0;
        seen[sym] = 1u;
        sum += f;
    }
    if (sum != L10) return 0;
    const uint8_t *lens_p = p + pos + 16u;
    uint64_t total_lane = 0ULL;
    for (int l = 0; l < LANES; l++) {
        uint32_t ll;
        memcpy(&ll, lens_p + (size_t)l * 4u, 4u);
        total_lane += ll;
    }
    return (hdr + total_lane <= (uint64_t)len) ? 1 : 0;
}

static inline int xv_validate_mode3_blob(const uint8_t *p, uint32_t len, int w, int h) {
    if (!p || len < 20u || w <= 0 || h <= 0) return 0;
    uint32_t bw, bh, c0, c1, c2;
    memcpy(&bw, p + 0u, 4u);
    memcpy(&bh, p + 4u, 4u);
    memcpy(&c0, p + 8u, 4u);
    memcpy(&c1, p + 12u, 4u);
    memcpy(&c2, p + 16u, 4u);
    if (bw != (uint32_t)w || bh != (uint32_t)h) return 0;
    if (!c0 || !c1 || !c2) return 0;
    if (20ULL + (uint64_t)c0 + (uint64_t)c1 + (uint64_t)c2 > (uint64_t)len) return 0;
    if (!xv_validate_tans10_stream(p + 20u, c0)) return 0;
    if (!xv_validate_tans10_stream(p + 20u + c0, c1)) return 0;
    if (!xv_validate_tans10_stream(p + 20u + c0 + c1, c2)) return 0;
    return 1;
}

static inline void put32(uint8_t *p, uint32_t v) { memcpy(p, &v, 4); }
static inline uint32_t get32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
static inline void put16(uint8_t *p, uint16_t v) { memcpy(p, &v, 2); }
static inline uint16_t get16(const uint8_t *p) { uint16_t v; memcpy(&v, p, 2); return v; }

static inline uint8_t xv_med_pred(uint8_t a, uint8_t b, uint8_t c) {
    int mn = a < b ? a : b;
    int mx = a > b ? a : b;
    if (c >= mx) return (uint8_t)mn;
    if (c <= mn) return (uint8_t)mx;
    return (uint8_t)((int)a + (int)b - (int)c);
}

/* SubGreen + MED 2D forward transform (bit-exact mod 256). */
static void xv_subgreen_med_fwd(const uint8_t *rgb, uint32_t w, uint32_t h, uint8_t *out) {
    size_t stride = (size_t)w * 3u;
    for (uint32_t y = 0; y < h; y++) {
        size_t row = (size_t)y * stride;
        for (uint32_t x = 0; x < w; x++) {
            size_t o = row + (size_t)x * 3u;
            uint8_t r = (uint8_t)(rgb[o] - rgb[o + 1u]);
            uint8_t g = rgb[o + 1u];
            uint8_t b = (uint8_t)(rgb[o + 2u] - rgb[o + 1u]);
            uint8_t cur[3] = {r, g, b};
            for (int c = 0; c < 3; c++) {
                uint8_t pred = 0;
                if (x > 0 && y > 0) {
                    size_t oa = o - 3u;
                    size_t ob = o - stride;
                    size_t oc = ob - 3u;
                    uint8_t ra = (uint8_t)(rgb[oa] - rgb[oa + 1u]);
                    uint8_t ga = rgb[oa + 1u];
                    uint8_t ba = (uint8_t)(rgb[oa + 2u] - rgb[oa + 1u]);
                    uint8_t rb = (uint8_t)(rgb[ob] - rgb[ob + 1u]);
                    uint8_t gb = rgb[ob + 1u];
                    uint8_t bb = (uint8_t)(rgb[ob + 2u] - rgb[ob + 1u]);
                    uint8_t rc = (uint8_t)(rgb[oc] - rgb[oc + 1u]);
                    uint8_t gc = rgb[oc + 1u];
                    uint8_t bc = (uint8_t)(rgb[oc + 2u] - rgb[oc + 1u]);
                    uint8_t pa = c == 0 ? ra : (c == 1 ? ga : ba);
                    uint8_t pb = c == 0 ? rb : (c == 1 ? gb : bb);
                    uint8_t pc = c == 0 ? rc : (c == 1 ? gc : bc);
                    pred = xv_med_pred(pa, pb, pc);
                } else if (x > 0) {
                    size_t oa = o - 3u;
                    pred = c == 0 ? (uint8_t)(rgb[oa] - rgb[oa + 1u])
                         : (c == 1 ? rgb[oa + 1u] : (uint8_t)(rgb[oa + 2u] - rgb[oa + 1u]));
                } else if (y > 0) {
                    size_t ob = o - stride;
                    pred = c == 0 ? (uint8_t)(rgb[ob] - rgb[ob + 1u])
                         : (c == 1 ? rgb[ob + 1u] : (uint8_t)(rgb[ob + 2u] - rgb[ob + 1u]));
                }
                out[o + (size_t)c] = (uint8_t)(cur[c] - pred);
            }
        }
    }
}

/* SubGreen + MED 2D inverse transform (in-place or src->dst, bit-exact mod 256). */
static void xv_subgreen_med_inv(const uint8_t *res, uint32_t w, uint32_t h, uint8_t *rgb) {
    size_t stride = (size_t)w * 3u;
    for (uint32_t y = 0; y < h; y++) {
        size_t row = (size_t)y * stride;
        for (uint32_t x = 0; x < w; x++) {
            size_t o = row + (size_t)x * 3u;
            uint8_t sg[3];
            for (int c = 0; c < 3; c++) {
                uint8_t pred = 0;
                if (x > 0 && y > 0) {
                    size_t oa = o - 3u;
                    size_t ob = o - stride;
                    size_t oc = ob - 3u;
                    uint8_t pa = c == 0 ? (uint8_t)(rgb[oa] - rgb[oa + 1u])
                               : (c == 1 ? rgb[oa + 1u] : (uint8_t)(rgb[oa + 2u] - rgb[oa + 1u]));
                    uint8_t pb = c == 0 ? (uint8_t)(rgb[ob] - rgb[ob + 1u])
                               : (c == 1 ? rgb[ob + 1u] : (uint8_t)(rgb[ob + 2u] - rgb[ob + 1u]));
                    uint8_t pc = c == 0 ? (uint8_t)(rgb[oc] - rgb[oc + 1u])
                               : (c == 1 ? rgb[oc + 1u] : (uint8_t)(rgb[oc + 2u] - rgb[oc + 1u]));
                    pred = xv_med_pred(pa, pb, pc);
                } else if (x > 0) {
                    size_t oa = o - 3u;
                    pred = c == 0 ? (uint8_t)(rgb[oa] - rgb[oa + 1u])
                         : (c == 1 ? rgb[oa + 1u] : (uint8_t)(rgb[oa + 2u] - rgb[oa + 1u]));
                } else if (y > 0) {
                    size_t ob = o - stride;
                    pred = c == 0 ? (uint8_t)(rgb[ob] - rgb[ob + 1u])
                         : (c == 1 ? rgb[ob + 1u] : (uint8_t)(rgb[ob + 2u] - rgb[ob + 1u]));
                }
                sg[c] = (uint8_t)(res[o + (size_t)c] + pred);
            }
            uint8_t g = sg[1];
            rgb[o]      = (uint8_t)(sg[0] + g);
            rgb[o + 1u] = g;
            rgb[o + 2u] = (uint8_t)(sg[2] + g);
        }
    }
}

static inline uint32_t xv_lz_hash4(const uint8_t *p) {
    uint32_t v;
    memcpy(&v, p, 4);
    return (v * 2654435761u) >> (32 - XV_LZ_HASH_BITS);
}

/*
 * Fast LZ4-style byte-aligned LZ77 compressor (zero external deps).
 * Token byte: high nibble = lit_len (15 => varint +255 bytes),
 *             low nibble  = match_len - 4 (15 => varint +255 bytes).
 * Followed by literals, then (unless at EOF) u16 LE distance in [1..65535].
 * Returns compressed length, or 0 if output would exceed cap.
 */
static size_t xv_lz_compress(const uint8_t *src, size_t n, uint8_t *dst, size_t cap, int32_t ht[XV_LZ_HASH_SIZE]) {
    if (n == 0 || cap < 8) return 0;
    for (size_t i = 0; i < XV_LZ_HASH_SIZE; i++) ht[i] = -1;
    size_t ip = 0, anchor = 0, op = 0;
    size_t limit = n > 12 ? n - 12 : 0;

    while (ip < limit) {
        uint32_t h = xv_lz_hash4(src + ip);
        int32_t ref_i = ht[h];
        ht[h] = (int32_t)ip;
        if (ref_i < 0) { ip++; continue; }
        size_t ref = (size_t)ref_i;
        size_t dist = ip - ref;
        if (dist == 0 || dist > XV_LZ_MAX_DIST || memcmp(src + ref, src + ip, 4) != 0) {
            ip++;
            continue;
        }
        size_t lit_len = ip - anchor;
        size_t mlen = 4;
        while (ip + mlen < n && src[ref + mlen] == src[ip + mlen]) mlen++;

        /* Emit token + literals + u16 distance. */
        size_t need = 1 + (lit_len >= 15 ? 1 + (lit_len - 15) / 255 : 0) + lit_len
                    + 2 + (mlen - 4 >= 15 ? 1 + (mlen - 19) / 255 : 0);
        if (op + need >= cap) return 0;

        uint8_t *tok = dst + op++;
        size_t lcode = lit_len >= 15 ? 15 : lit_len;
        size_t mcode = (mlen - 4) >= 15 ? 15 : (mlen - 4);
        *tok = (uint8_t)((lcode << 4) | mcode);
        if (lcode == 15) {
            size_t rem = lit_len - 15;
            while (rem >= 255) { dst[op++] = 255; rem -= 255; }
            dst[op++] = (uint8_t)rem;
        }
        if (lit_len) { memcpy(dst + op, src + anchor, lit_len); op += lit_len; }
        put16(dst + op, (uint16_t)dist);
        op += 2;
        if (mcode == 15) {
            size_t rem = mlen - 19;
            while (rem >= 255) { dst[op++] = 255; rem -= 255; }
            dst[op++] = (uint8_t)rem;
        }
        ip += mlen;
        anchor = ip;
        if (ip < limit) {
            ht[xv_lz_hash4(src + ip - 2)] = (int32_t)(ip - 2);
        }
    }

    size_t lit_len = n - anchor;
    size_t need = 1 + (lit_len >= 15 ? 1 + (lit_len - 15) / 255 : 0) + lit_len;
    if (op + need > cap) return 0;
    size_t lcode = lit_len >= 15 ? 15 : lit_len;
    dst[op++] = (uint8_t)(lcode << 4);
    if (lcode == 15) {
        size_t rem = lit_len - 15;
        while (rem >= 255) { dst[op++] = 255; rem -= 255; }
        dst[op++] = (uint8_t)rem;
    }
    if (lit_len) { memcpy(dst + op, src + anchor, lit_len); op += lit_len; }
    return op;
}

static int xv_lz_decompress(const uint8_t *src, size_t src_len, uint8_t *dst, size_t dst_len) {
    size_t ip = 0, op = 0;
    while (ip < src_len) {
        uint8_t tok = src[ip++];
        size_t lit_len = (size_t)(tok >> 4);
        if (lit_len == 15) {
            uint8_t s;
            do {
                if (ip >= src_len) return -1;
                s = src[ip++];
                if (lit_len > dst_len - op) return -1;
                lit_len += s;
            } while (s == 255);
        }
        if (lit_len > src_len - ip || lit_len > dst_len - op) return -1;
        if (lit_len) {
            memcpy(dst + op, src + ip, lit_len);
            ip += lit_len;
            op += lit_len;
        }
        if (ip == src_len) break;
        if (src_len - ip < 2) return -1;
        size_t dist = (size_t)get16(src + ip);
        ip += 2;
        if (dist == 0 || dist > op) return -1;
        size_t mlen = (size_t)(tok & 0x0Fu);
        if (mlen == 15) {
            uint8_t s;
            do {
                if (ip >= src_len) return -1;
                s = src[ip++];
                if (mlen > dst_len - op) return -1;
                mlen += s;
            } while (s == 255);
        }
        if (mlen > dst_len - op || 4u > (dst_len - op) - mlen) return -1;
        mlen += 4u;
        for (size_t i = 0; i < mlen; i++) {
            dst[op + i] = dst[op - dist + i];
        }
        op += mlen;
    }
    return (op == dst_len) ? 0 : -1;
}

XV_EXPORT xv_ctx *xv_ctx_create(void) {
    return (xv_ctx *)calloc(1, sizeof(xv_ctx));
}

XV_EXPORT void xv_ctx_destroy(xv_ctx *ctx) {
    if (!ctx) return;
    free(ctx->delta);
    free(ctx->res);
    free(ctx->work);
    free(ctx->pad);
    free(ctx->alt);
    free(ctx->tans_buf);
    free(ctx->tans_rev);
    free(ctx->scrl_delta);
    free(ctx->scrl_meta);
    free(ctx);
}

static uint64_t xv_row_fingerprint(const uint8_t *row, int w, int *is_uniform) {
    int samples = w < 64 ? w : 64;
    uint8_t r0 = row[0], g0 = row[1], b0 = row[2];
    int uniform = 1;
    uint64_t h = 14695981039346656037ULL;
    for (int i = 0; i < samples; i++) {
        int x = (samples == w) ? i : (int)((int64_t)i * (int64_t)(w - 1) / (int64_t)(samples - 1));
        size_t o = (size_t)x * 3u;
        uint8_t r = row[o], g = row[o + 1u], b = row[o + 2u];
        if (r != r0 || g != g0 || b != b0) uniform = 0;
        h ^= (uint64_t)r; h *= 1099511628211ULL;
        h ^= (uint64_t)g; h *= 1099511628211ULL;
        h ^= (uint64_t)b; h *= 1099511628211ULL;
    }
    *is_uniform = uniform;
    return h;
}

typedef struct {
    uint64_t hash;
    int32_t  row;
    uint16_t count;
    uint16_t used;
} xv_row_slot;

/*
 * Fast 1D vertical scroll detector via sampled row fingerprints + exact memcmp.
 * Returns dominant non-zero shift dy such that cur[y] matches prev[y + dy], or 0.
 */
static int xv_detect_scroll_dy(xv_ctx *ctx, const uint8_t *prev, const uint8_t *cur, int w, int h) {
    if (!ctx || !prev || !cur || w <= 0 || h < 8) return 0;
    size_t hcap = 16u;
    while (hcap < (size_t)h * 2u) hcap <<= 1;
    size_t vote_n = (size_t)h * 2u + 1u;
    size_t tab_bytes = hcap * sizeof(xv_row_slot);
    size_t vote_bytes = vote_n * sizeof(uint32_t);
    size_t align_pad = 16u;
    if (!xv_grow(&ctx->scrl_meta, &ctx->scrl_meta_cap, tab_bytes + align_pad + vote_bytes)) return 0;

    xv_row_slot *tab = (xv_row_slot *)(((uintptr_t)ctx->scrl_meta + 7u) & ~(uintptr_t)7u);
    uint32_t *votes = (uint32_t *)(((uintptr_t)tab + tab_bytes + 7u) & ~(uintptr_t)7u);
    memset(tab, 0, tab_bytes);
    memset(votes, 0, vote_bytes);

    size_t mask = hcap - 1u;
    size_t stride = (size_t)w * 3u;
    for (int y = 0; y < h; y++) {
        int uniform = 0;
        uint64_t fp = xv_row_fingerprint(prev + (size_t)y * stride, w, &uniform);
        if (uniform) continue;
        size_t s = (size_t)(fp * 11400714819323198485ULL) & mask;
        while (tab[s].used && tab[s].hash != fp) s = (s + 1u) & mask;
        if (!tab[s].used) {
            tab[s].hash = fp;
            tab[s].row = (int32_t)y;
            tab[s].count = 1u;
            tab[s].used = 1u;
        } else if (tab[s].count < 65535u) {
            tab[s].count++;
        }
    }

    int best_dy = 0;
    uint32_t best_votes = 0u;
    for (int y = 0; y < h; y++) {
        int uniform = 0;
        uint64_t fp = xv_row_fingerprint(cur + (size_t)y * stride, w, &uniform);
        if (uniform) continue;
        size_t s = (size_t)(fp * 11400714819323198485ULL) & mask;
        while (tab[s].used && tab[s].hash != fp) s = (s + 1u) & mask;
        if (!tab[s].used || tab[s].count != 1u) continue;
        int sy = (int)tab[s].row;
        if (sy == y) continue;
        if (memcmp(cur + (size_t)y * stride, prev + (size_t)sy * stride, stride) != 0) continue;
        int dy = sy - y;
        size_t vi = (size_t)(dy + h);
        uint32_t v = ++votes[vi];
        if (v > best_votes) {
            best_votes = v;
            best_dy = dy;
        }
    }

    uint32_t min_votes = (h >= 64) ? 8u : (h >= 16 ? 4u : 2u);
    return (best_votes >= min_votes) ? best_dy : 0;
}

static void xv_apply_scroll_delta(const uint8_t *rgb, const uint8_t *prev, int w, int h, int dy, uint8_t *out) {
    size_t stride = (size_t)w * 3u;
    for (int y = 0; y < h; y++) {
        int64_t sy = (int64_t)y + (int64_t)dy;
        const uint8_t *src = rgb + (size_t)y * stride;
        uint8_t *dst = out + (size_t)y * stride;
        if (sy >= 0 && sy < (int64_t)h) {
            const uint8_t *prow = prev + (size_t)sy * stride;
            for (size_t x = 0; x < stride; x++) dst[x] = (uint8_t)(src[x] - prow[x]);
        } else {
            memcpy(dst, src, stride);
        }
    }
}

XV_EXPORT int xv_encode_frame_ctx(xv_ctx *ctx, const uint8_t *rgb, int w, int h,
                                  const uint8_t *prev, uint8_t *out, int cap) {
    size_t raw = 0u;
    if (!ctx || !rgb || !out || cap <= 0 || !xv_raw_bytes_checked(w, h, &raw)) return -1;
    size_t npix = (size_t)w * (size_t)h, pad_n = (npix + 7u) & ~7ULL;
    if ((size_t)cap < 5u + raw + 64u) return -1;
    const uint8_t *src = rgb;

    if (prev) {
        if (!xv_grow(&ctx->delta, &ctx->delta_cap, raw)) return -1;
        uint8_t nz = 0;
        for (size_t i = 0; i < raw; i++) {
            uint8_t d = (uint8_t)(rgb[i] - prev[i]);
            ctx->delta[i] = d;
            nz |= d;
        }
        if (!nz) { out[0] = 3; put32(out + 1, 0); return 5; }
        src = ctx->delta;
    }
    if (!xv_grow(&ctx->work, &ctx->work_cap, pad_n * 7u + 65536u)) return -1;
    size_t csz = encode_mode3_rgb2d(src, (uint32_t)w, (uint32_t)h, out + 5, ctx->work);
    if (csz == 0 || csz >= raw) {
        out[0] = 2; put32(out + 1, (uint32_t)raw); memcpy(out + 5, rgb, raw);
        return (int)(5u + raw);
    }
    out[0] = prev ? 1 : 0;
    put32(out + 1, (uint32_t)csz);
    return (int)(5u + csz);
}

XV_EXPORT int xv_encode_frame_v2_ctx(xv_ctx *ctx, const uint8_t *rgb, int w, int h,
                                     const uint8_t *prev, uint8_t *out, int cap) {
    size_t raw = 0u;
    if (!ctx || !rgb || !out || cap <= 0 || !xv_raw_bytes_checked(w, h, &raw)) return -1;
    if ((size_t)cap < 5u + raw + 64u) return -1;

    const uint8_t *src = rgb;
    if (prev) {
        if (!xv_grow(&ctx->delta, &ctx->delta_cap, raw)) return -1;
        uint8_t nz = 0;
        for (size_t i = 0; i < raw; i++) {
            uint8_t d = (uint8_t)(rgb[i] - prev[i]);
            ctx->delta[i] = d;
            nz |= d;
        }
        if (!nz) { out[0] = 3; put32(out + 1, 0); return 5; }
        src = ctx->delta;
    }

    int best_n = -1;
    if (xv_grow(&ctx->res, &ctx->res_cap, raw)) {
        size_t alt_cap = raw + 128u;
        if (xv_grow(&ctx->alt, &ctx->alt_cap, alt_cap)) {
            xv_subgreen_med_fwd(src, (uint32_t)w, (uint32_t)h, ctx->res);
            size_t lz_n = xv_lz_compress(ctx->res, raw, ctx->alt + 12u, alt_cap - 12u, ctx->ht);
            if (lz_n > 0u) {
                if ((17u + lz_n) < (5u + raw) && (17u + lz_n) <= (size_t)cap) {
                    uint32_t psz = (uint32_t)(12u + lz_n);
                    out[0] = prev ? 6 : 5;
                    put32(out + 1, psz);
                    put32(out + 5, (uint32_t)w);
                    put32(out + 9, (uint32_t)h);
                    put32(out + 13, (uint32_t)lz_n);
                    memcpy(out + 17, ctx->alt + 12u, lz_n);
                    best_n = (int)(17u + lz_n);
                }
                /* Zero-aware 5-lane GPR-only tANS-11 entropy stage (types 7/8). */
                if (lz_n <= raw + 128u &&
                    xv_grow(&ctx->tans_buf, &ctx->tans_buf_cap, lz_n + 1024u) &&
                    xv_grow(&ctx->tans_rev, &ctx->tans_rev_cap, lz_n * 2u + 64u)) {
                    size_t t_len = xt11_compress(
                        ctx->alt + 12u, lz_n,
                        ctx->tans_buf, ctx->tans_buf_cap,
                        ctx->tans_rev, ctx->tans_rev_cap
                    );
                    size_t cand_n = 21u + t_len;
                    if (t_len > 0u && cand_n <= (size_t)cap &&
                        (best_n < 0 ? cand_n < (5u + raw) : cand_n < (size_t)best_n)) {
                        uint32_t psz = (uint32_t)(16u + t_len);
                        out[0] = prev ? 8 : 7;
                        put32(out + 1, psz);
                        put32(out + 5, (uint32_t)w);
                        put32(out + 9, (uint32_t)h);
                        put32(out + 13, (uint32_t)lz_n);
                        put32(out + 17, (uint32_t)t_len);
                        memcpy(out + 21, ctx->tans_buf, t_len);
                        best_n = (int)cand_n;
                    }
                }
            }
        }
    }

    /* 1D vertical scroll prediction (type 9 = P-SCRL) only when standard P isn't already tiny. */
    if (prev && (best_n < 0 || (size_t)best_n > raw / 64u)) {
        int dy = xv_detect_scroll_dy(ctx, prev, rgb, w, h);
        if (dy != 0 &&
            xv_grow(&ctx->scrl_delta, &ctx->scrl_delta_cap, raw) &&
            xv_grow(&ctx->res, &ctx->res_cap, raw) &&
            xv_grow(&ctx->alt, &ctx->alt_cap, raw + 128u)) {
            xv_apply_scroll_delta(rgb, prev, w, h, dy, ctx->scrl_delta);
            xv_subgreen_med_fwd(ctx->scrl_delta, (uint32_t)w, (uint32_t)h, ctx->res);
            size_t lz_n = xv_lz_compress(ctx->res, raw, ctx->alt + 12u, raw + 116u, ctx->ht);
            if (lz_n > 0u && lz_n <= raw + 128u &&
                xv_grow(&ctx->tans_buf, &ctx->tans_buf_cap, lz_n + 1024u) &&
                xv_grow(&ctx->tans_rev, &ctx->tans_rev_cap, lz_n * 2u + 64u)) {
                size_t t_len = xt11_compress(
                    ctx->alt + 12u, lz_n,
                    ctx->tans_buf, ctx->tans_buf_cap,
                    ctx->tans_rev, ctx->tans_rev_cap
                );
                size_t cand_n = 25u + t_len;
                if (t_len > 0u && cand_n <= (size_t)cap &&
                    (best_n < 0 ? cand_n < (5u + raw) : cand_n < (size_t)best_n)) {
                    uint32_t psz = (uint32_t)(20u + t_len);
                    uint32_t dy_u;
                    int32_t dy32 = (int32_t)dy;
                    memcpy(&dy_u, &dy32, 4u);
                    out[0] = 9;
                    put32(out + 1, psz);
                    put32(out + 5, (uint32_t)w);
                    put32(out + 9, (uint32_t)h);
                    put32(out + 13, dy_u);
                    put32(out + 17, (uint32_t)lz_n);
                    put32(out + 21, (uint32_t)t_len);
                    memcpy(out + 25, ctx->tans_buf, t_len);
                    best_n = (int)cand_n;
                }
            }
        }
    }

    /* Fast-path: skip expensive Mode 3 tANS-10 pass if LZ77/tANS-11/P-SCRL already <= 3.125% raw. */
    if (best_n > 0 && (size_t)best_n <= raw / 32u) {
        return best_n;
    }

    size_t npix = (size_t)w * (size_t)h, pad_n = (npix + 7u) & ~7ULL;
    if (!xv_grow(&ctx->work, &ctx->work_cap, pad_n * 7u + 65536u)) {
        if (best_n > 0) return best_n;
        out[0] = 2; put32(out + 1, (uint32_t)raw); memcpy(out + 5, rgb, raw);
        return (int)(5u + raw);
    }
    if (xv_grow(&ctx->alt, &ctx->alt_cap, raw * 2u + 4096u)) {
        size_t csz = encode_mode3_rgb2d(src, (uint32_t)w, (uint32_t)h, ctx->alt, ctx->work);
        if (csz > 0u && csz < raw && (best_n < 0 || (5u + csz) < (size_t)best_n)) {
            out[0] = prev ? 1 : 0;
            put32(out + 1, (uint32_t)csz);
            memcpy(out + 5, ctx->alt, csz);
            return (int)(5u + csz);
        }
    }
    if (best_n > 0) return best_n;
    out[0] = 2; put32(out + 1, (uint32_t)raw); memcpy(out + 5, rgb, raw);
    return (int)(5u + raw);
}

XV_EXPORT int xv_decode_frame_ctx(xv_ctx *ctx, const uint8_t *in, int len, int w, int h,
                                  const uint8_t *prev, uint8_t *rgb) {
    size_t raw = 0u;
    if (!ctx || !in || len < 5 || !rgb || !xv_raw_bytes_checked(w, h, &raw)) return -1;
    uint8_t type = in[0];
    uint32_t psz = get32(in + 1);
    if ((uint64_t)psz + 5ULL > (uint64_t)len) return -1;
    if (type == 3) { if (!prev) return -1; memcpy(rgb, prev, raw); return 0; }
    if (type == 2) { if (psz != raw) return -1; memcpy(rgb, in + 5, raw); return 0; }
    if (type == 5 || type == 6) {
        if (psz < 12u) return -1;
        uint32_t bw = get32(in + 5), bh = get32(in + 9), lz_len = get32(in + 13);
        if (bw != (uint32_t)w || bh != (uint32_t)h || (uint64_t)lz_len + 12ULL != (uint64_t)psz) return -1;
        if (type == 6 && !prev) return -1;
        if (!xv_grow(&ctx->res, &ctx->res_cap, raw)) return -1;
        if (xv_lz_decompress(in + 17, lz_len, ctx->res, raw) != 0) return -1;
        xv_subgreen_med_inv(ctx->res, (uint32_t)w, (uint32_t)h, rgb);
        if (type == 6) {
            for (size_t i = 0; i < raw; i++) rgb[i] = (uint8_t)(rgb[i] + prev[i]);
        }
        return 0;
    }
    if (type == 7 || type == 8) {
        if (psz < 16u) return -1;
        uint32_t bw = get32(in + 5), bh = get32(in + 9);
        uint32_t lz_len = get32(in + 13), t_len = get32(in + 17);
        if (bw != (uint32_t)w || bh != (uint32_t)h) return -1;
        if ((uint64_t)t_len + 16ULL != (uint64_t)psz) return -1;
        if (lz_len == 0u || (size_t)lz_len > raw + 128u) return -1;
        if (type == 8 && !prev) return -1;
        if (!xv_grow(&ctx->alt, &ctx->alt_cap, (size_t)lz_len)) return -1;
        if (!xv_grow(&ctx->res, &ctx->res_cap, raw)) return -1;
        if (xt11_decompress(in + 21, (size_t)t_len, ctx->alt, (size_t)lz_len) != 0) return -1;
        if (xv_lz_decompress(ctx->alt, (size_t)lz_len, ctx->res, raw) != 0) return -1;
        xv_subgreen_med_inv(ctx->res, (uint32_t)w, (uint32_t)h, rgb);
        if (type == 8) {
            for (size_t i = 0; i < raw; i++) rgb[i] = (uint8_t)(rgb[i] + prev[i]);
        }
        return 0;
    }
    if (type == 9) {
        if (psz < 20u || !prev) return -1;
        uint32_t bw = get32(in + 5), bh = get32(in + 9);
        uint32_t dy_u = get32(in + 13);
        int32_t dy;
        memcpy(&dy, &dy_u, 4u);
        uint32_t lz_len = get32(in + 17), t_len = get32(in + 21);
        if (bw != (uint32_t)w || bh != (uint32_t)h) return -1;
        if (dy == 0 || (int64_t)dy <= -(int64_t)h || (int64_t)dy >= (int64_t)h) return -1;
        if ((uint64_t)t_len + 20ULL != (uint64_t)psz) return -1;
        if (lz_len == 0u || (size_t)lz_len > raw + 128u) return -1;
        if (!xv_grow(&ctx->alt, &ctx->alt_cap, (size_t)lz_len)) return -1;
        if (!xv_grow(&ctx->res, &ctx->res_cap, raw)) return -1;
        if (xt11_decompress(in + 25, (size_t)t_len, ctx->alt, (size_t)lz_len) != 0) return -1;
        if (xv_lz_decompress(ctx->alt, (size_t)lz_len, ctx->res, raw) != 0) return -1;
        xv_subgreen_med_inv(ctx->res, (uint32_t)w, (uint32_t)h, rgb);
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
    if (type > 1) return -1;
    if (!xv_validate_mode3_blob(in + 5, psz, w, h)) return -1;
    if (type == 1 && !prev) return -1;

    if (!xv_grow(&ctx->pad, &ctx->pad_cap, (size_t)psz + 16u)) return -1;
    memcpy(ctx->pad, in + 5, psz);
    memset(ctx->pad + psz, 0, 16);
    size_t pad_n = ((size_t)w * (size_t)h + 7u) & ~7ULL;
    if (!xv_grow(&ctx->work, &ctx->work_cap, pad_n * 7u + 65536u)) return -1;

    decode_mode3_rgb2d(ctx->pad, rgb, ctx->work);
    if (type == 1) {
        for (size_t i = 0; i < raw; i++) rgb[i] = (uint8_t)(rgb[i] + prev[i]);
    }
    return 0;
}

XV_EXPORT int xv_encode_frame(const uint8_t *rgb, int w, int h,
                              const uint8_t *prev, uint8_t *out, int cap) {
    return xv_encode_frame_ctx(&g_default_ctx, rgb, w, h, prev, out, cap);
}

XV_EXPORT int xv_decode_frame(const uint8_t *in, int len, int w, int h,
                              const uint8_t *prev, uint8_t *rgb) {
    return xv_decode_frame_ctx(&g_default_ctx, in, len, w, h, prev, rgb);
}

XV_EXPORT int xv_max_frame(int w, int h) {
    size_t raw = 0u;
    if (!xv_raw_bytes_checked(w, h, &raw)) return -1;
    if (raw > ((size_t)INT_MAX - 4096u) / 2u) return -1;
    return (int)(raw * 2u + 4096u);
}

XV_EXPORT int xv_compress_plane(const uint8_t *plane, int w, int h, uint8_t *out, int cap) {
    size_t npix = 0u;
    if (!plane || !out || cap <= 0 || !xv_raw_bytes_checked(w, h, &npix)) return -1;
    size_t pad_n = ((size_t)w * (size_t)h + 7u) & ~7ULL;
    if ((size_t)cap < npix + 64u) return -1;
    if (!xv_grow(&g_default_ctx.work, &g_default_ctx.work_cap, pad_n * 7u + 65536u)) return -1;
    size_t c = encode_mode3_rgb2d(plane, (uint32_t)w, (uint32_t)h, out, g_default_ctx.work);
    if (c == 0 || c >= npix) return 0;
    return (int)c;
}

XV_EXPORT int xv_decompress_plane(const uint8_t *in, int len, int w, int h, uint8_t *plane) {
    size_t npix = 0u;
    if (!in || !plane || len < 20 || !xv_raw_bytes_checked(w, h, &npix)) return -1;
    if (!xv_validate_mode3_blob(in, (uint32_t)len, w, h)) return -1;
    size_t pad_n = ((size_t)w * (size_t)h + 7u) & ~7ULL;
    if (!xv_grow(&g_default_ctx.pad, &g_default_ctx.pad_cap, (size_t)len + 16u)) return -1;
    if (!xv_grow(&g_default_ctx.work, &g_default_ctx.work_cap, pad_n * 7u + 65536u)) return -1;
    memcpy(g_default_ctx.pad, in, (size_t)len);
    memset(g_default_ctx.pad + len, 0, 16);
    decode_mode3_rgb2d(g_default_ctx.pad, plane, g_default_ctx.work);
    return (int)npix;
}
