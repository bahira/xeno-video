/*
 * xeno_xv2_container.h — Canonical .xv2 container format with per-frame XVL1
 * CRC32C integrity seals and keyframe random-access seek index.
 *
 * Wire format (little-endian):
 *   Header (28 bytes):
 *     [0..3]   magic     "XV2\x01"
 *     [4..7]   width     u32
 *     [8..11]  height    u32
 *     [12..15] fps       u32
 *     [16..19] keyint    u32
 *     [20..23] n_frames  u32
 *     [24..27] hdr_crc   u32 CRC32C of bytes [0..23]
 *
 *   Records (n_frames times):
 *     [0..11]  xvl_header_t (magic='XVL1', tile_len=frame_len, crc32c)
 *     [...]    .xv frame packet (types 0..9)
 *
 *   Optional Footer Index (allows O(log K) seek to any keyframe):
 *     [0..3]         magic     "IDX1"
 *     [4..7]         n_keys    u32 LE
 *     [8..8+12K-1]   K entries of [frame_idx:u32 LE][file_offset:u64 LE]
 *     [end-16..end-9] idx_off  u64 LE (byte offset of "IDX1")
 *     [end-8..end-5]  idx_crc  u32 LE (CRC32C of "IDX1"..idx_off inclusive)
 *     [end-4..end-1]  magic    "XVE2"
 */
#ifndef XENO_XV2_CONTAINER_H
#define XENO_XV2_CONTAINER_H

#include "xeno_video_lazarus.h"

#include <limits.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define XV2_MAGIC_0 'X'
#define XV2_MAGIC_1 'V'
#define XV2_MAGIC_2 '2'
#define XV2_MAGIC_3 0x01u
#define XV2_HEADER_BYTES 28u
#define XV2_MAX_DIM 16384u
#define XV2_MAX_INDEX_BYTES (64u * 1024u * 1024u)
#define XV2_IDX_MAGIC 0x31584449u /* 'IDX1' */
#define XV2_END_MAGIC 0x32455658u /* 'XVE2' */

#if defined(_WIN32)
static inline int xv2_fseek64(FILE *fp, int64_t off, int whence) {
    return _fseeki64(fp, (__int64)off, whence);
}
static inline int64_t xv2_ftell64(FILE *fp) {
    return (int64_t)_ftelli64(fp);
}
#else
static inline int xv2_fseek64(FILE *fp, int64_t off, int whence) {
    return fseeko(fp, (off_t)off, whence);
}
static inline int64_t xv2_ftell64(FILE *fp) {
    return (int64_t)ftello(fp);
}
#endif

typedef struct {
    uint32_t width;
    uint32_t height;
    uint32_t fps;
    uint32_t keyint;
    uint32_t n_frames;
} xv2_header_t;

typedef struct {
    uint32_t frame_idx;
    uint64_t offset;
} xv2_seek_entry_t;

static inline void xv2_put32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static inline uint32_t xv2_get32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static inline void xv2_put64(uint8_t *p, uint64_t v) {
    xv2_put32(p, (uint32_t)(v & 0xFFFFFFFFu));
    xv2_put32(p + 4u, (uint32_t)(v >> 32));
}

static inline uint64_t xv2_get64(const uint8_t *p) {
    return (uint64_t)xv2_get32(p) | ((uint64_t)xv2_get32(p + 4u) << 32);
}

static inline int xv2_checked_raw_bytes(uint32_t w, uint32_t h, size_t *out) {
    if (w == 0u || h == 0u || w > XV2_MAX_DIM || h > XV2_MAX_DIM) return -1;
    uint64_t total = (uint64_t)w * (uint64_t)h * 3u;
    if (total > (uint64_t)SIZE_MAX || total > (uint64_t)INT_MAX) return -1;
    if (out) *out = (size_t)total;
    return 0;
}

static inline void xv2_encode_header(const xv2_header_t *h, uint8_t out[XV2_HEADER_BYTES]) {
    out[0] = XV2_MAGIC_0;
    out[1] = XV2_MAGIC_1;
    out[2] = XV2_MAGIC_2;
    out[3] = XV2_MAGIC_3;
    xv2_put32(out + 4u, h->width);
    xv2_put32(out + 8u, h->height);
    xv2_put32(out + 12u, h->fps);
    xv2_put32(out + 16u, h->keyint);
    xv2_put32(out + 20u, h->n_frames);
    xv2_put32(out + 24u, xvl_crc32c(out, 24u));
}

static inline int xv2_decode_header(const uint8_t in[XV2_HEADER_BYTES], xv2_header_t *h) {
    if (!in || !h) return -1;
    if (in[0] != XV2_MAGIC_0 || in[1] != XV2_MAGIC_1 ||
        in[2] != XV2_MAGIC_2 || in[3] != XV2_MAGIC_3) {
        return -1;
    }
    if (xvl_crc32c(in, 24u) != xv2_get32(in + 24u)) return -2;
    h->width = xv2_get32(in + 4u);
    h->height = xv2_get32(in + 8u);
    h->fps = xv2_get32(in + 12u);
    h->keyint = xv2_get32(in + 16u);
    h->n_frames = xv2_get32(in + 20u);
    if (xv2_checked_raw_bytes(h->width, h->height, NULL) != 0) return -3;
    return 0;
}

static inline void xv2_encode_xvl(const xvl_header_t *hdr, uint8_t out[XVL_HEADER_BYTES]) {
    xv2_put32(out + 0u, hdr->magic);
    xv2_put32(out + 4u, hdr->tile_len);
    xv2_put32(out + 8u, hdr->crc32c);
}

static inline int xv2_write_index(FILE *fp, uint64_t idx_off, const xv2_seek_entry_t *entries, uint32_t n_keys) {
    if (!fp || (n_keys > 0u && !entries)) return -1;
    if ((uint64_t)n_keys > (uint64_t)(XV2_MAX_INDEX_BYTES - 16u) / 12u) return -1;
    size_t body_len = 8u + (size_t)n_keys * 12u + 8u; /* IDX1 + n_keys + entries + idx_off */
    uint8_t *buf = (uint8_t *)malloc(body_len + 8u);
    if (!buf) return -1;
    xv2_put32(buf + 0u, XV2_IDX_MAGIC);
    xv2_put32(buf + 4u, n_keys);
    for (uint32_t i = 0; i < n_keys; i++) {
        size_t o = 8u + (size_t)i * 12u;
        xv2_put32(buf + o, entries[i].frame_idx);
        xv2_put64(buf + o + 4u, entries[i].offset);
    }
    xv2_put64(buf + 8u + (size_t)n_keys * 12u, idx_off);
    uint32_t crc = xvl_crc32c(buf, body_len);
    xv2_put32(buf + body_len, crc);
    xv2_put32(buf + body_len + 4u, XV2_END_MAGIC);
    int ok = (fwrite(buf, 1, body_len + 8u, fp) == body_len + 8u) ? 0 : -1;
    free(buf);
    return ok;
}

/* Read footer seek index if present. Returns keyframe count (>=0) or -1 on missing/corrupt. */
static inline int xv2_read_index(FILE *fp, xv2_seek_entry_t **out_entries, uint32_t *out_n) {
    if (!fp || !out_entries || !out_n) return -1;
    *out_entries = NULL;
    *out_n = 0u;
    if (xv2_fseek64(fp, 0, SEEK_END) != 0) return -1;
    int64_t fsz_l = xv2_ftell64(fp);
    if (fsz_l < (int64_t)(XV2_HEADER_BYTES + 24u)) return -1;
    uint64_t fsz = (uint64_t)fsz_l;
    if (xv2_fseek64(fp, (int64_t)(fsz - 16u), SEEK_SET) != 0) return -1;
    uint8_t tail[16];
    if (fread(tail, 1, 16u, fp) != 16u) return -1;
    if (xv2_get32(tail + 12u) != XV2_END_MAGIC) return -1;
    uint64_t idx_off = xv2_get64(tail);
    uint32_t stored_crc = xv2_get32(tail + 8u);
    if (idx_off < XV2_HEADER_BYTES || idx_off >= fsz - 16u || idx_off > (uint64_t)INT64_MAX) return -1;
    uint64_t body_len_u64 = fsz - 8u - idx_off;
    if (body_len_u64 < 16u || body_len_u64 > (uint64_t)XV2_MAX_INDEX_BYTES ||
        body_len_u64 > (uint64_t)SIZE_MAX) {
        return -1;
    }
    size_t body_len = (size_t)body_len_u64;
    uint8_t *buf = (uint8_t *)malloc(body_len);
    if (!buf) return -1;
    if (xv2_fseek64(fp, (int64_t)idx_off, SEEK_SET) != 0 || fread(buf, 1, body_len, fp) != body_len) {
        free(buf);
        return -1;
    }
    if (xvl_crc32c(buf, body_len) != stored_crc || xv2_get32(buf) != XV2_IDX_MAGIC) {
        free(buf);
        return -1;
    }
    uint32_t n_keys = xv2_get32(buf + 4u);
    if (8u + (uint64_t)n_keys * 12u + 8u != body_len_u64) {
        free(buf);
        return -1;
    }
    xv2_seek_entry_t *arr = NULL;
    if (n_keys > 0u) {
        arr = (xv2_seek_entry_t *)malloc((size_t)n_keys * sizeof(xv2_seek_entry_t));
        if (!arr) {
            free(buf);
            return -1;
        }
        for (uint32_t i = 0; i < n_keys; i++) {
            size_t o = 8u + (size_t)i * 12u;
            arr[i].frame_idx = xv2_get32(buf + o);
            arr[i].offset = xv2_get64(buf + o + 4u);
        }
    }
    free(buf);
    *out_entries = arr;
    *out_n = n_keys;
    return (int)n_keys;
}

/* Return file offset of the latest keyframe <= target_frame (O(log K)). */
static inline int xv2_seek_keyframe(
    const xv2_seek_entry_t *entries,
    uint32_t n_keys,
    uint32_t target_frame,
    xv2_seek_entry_t *out
) {
    if (!entries || n_keys == 0u || !out) return -1;
    uint32_t lo = 0u, hi = n_keys;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2u;
        if (entries[mid].frame_idx <= target_frame) lo = mid + 1u;
        else hi = mid;
    }
    if (lo == 0u) return -1;
    *out = entries[lo - 1u];
    return 0;
}

#endif /* XENO_XV2_CONTAINER_H */
