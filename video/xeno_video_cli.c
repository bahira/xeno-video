/*
 * xeno_video_cli.c — Standalone zero-dependency CLI for .xv2 containers.
 *
 * Subcommands:
 *   xeno_video_cli info   <file.xv2|->
 *   xeno_video_cli verify <file.xv2|->
 *   xeno_video_cli encode <out.xv2|-> <w> <h> <fps> <keyint> <in.rgb24|->
 *   xeno_video_cli decode <in.xv2|-> <out.rgb24|->
 *   xeno_video_cli seek   <in.xv2> <frame_idx> <out.rgb24|->
 *   xeno_video_cli diff   <a.xv2> <b.xv2>
 *   xeno_video_cli heal   <in.xv2> <out.xv2> <frame_idx> <off1[,off2[,off3[,off4]]]>
 *   xeno_video_cli selftest
 */
#define _POSIX_C_SOURCE 200809L
#define _FILE_OFFSET_BITS 64
#include "xeno_video.h"
#include "xeno_xv2_container.h"

#include <errno.h>
#include <inttypes.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *type_name(uint8_t t) {
    switch (t) {
        case 0: return "I";
        case 1: return "P";
        case 2: return "raw";
        case 3: return "skip";
        case 4: return "P4";
        case 5: return "I-LZ";
        case 6: return "P-LZ";
        case 7: return "I-LZT";
        case 8: return "P-LZT";
        case 9: return "P-SCRL";
        default: return "?";
    }
}

static int read_exact(FILE *fp, uint8_t *buf, size_t n) {
    return (n == 0u || fread(buf, 1, n, fp) == n) ? 0 : -1;
}

static int read_frame_eof(FILE *fp, uint8_t *buf, size_t n) {
    size_t got = fread(buf, 1, n, fp);
    if (got == n) return 1;      /* full frame read */
    if (got == 0u && feof(fp)) return 0; /* clean EOF */
    return -1;                   /* truncated frame or I/O error */
}

static int parse_u32_strict(const char *s, uint32_t *out) {
    if (!s || !*s || !out || *s == '-' || *s == '+') return -1;
    char *end = NULL;
    errno = 0;
    unsigned long long v = strtoull(s, &end, 10);
    if (errno != 0 || end == s || *end != '\0' || v > (unsigned long long)UINT32_MAX) return -1;
    *out = (uint32_t)v;
    return 0;
}

static int verify_idx1_stream(FILE *fp, const uint8_t magic4[4], uint32_t *out_keys) {
    uint8_t nk_buf[4];
    if (read_exact(fp, nk_buf, 4u) != 0) return -1;
    uint32_t n_keys = xv2_get32(nk_buf);
    if ((uint64_t)n_keys > (uint64_t)(XV2_MAX_INDEX_BYTES - 16u) / 12u) return -1;
    size_t body_len = 8u + (size_t)n_keys * 12u + 8u;
    uint8_t *buf = (uint8_t *)malloc(body_len + 8u);
    if (!buf) return -1;
    memcpy(buf, magic4, 4u);
    memcpy(buf + 4u, nk_buf, 4u);
    size_t rem = body_len + 8u - 8u;
    if (read_exact(fp, buf + 8u, rem) != 0) {
        free(buf);
        return -1;
    }
    uint32_t stored_crc = xv2_get32(buf + body_len);
    uint32_t end_magic = xv2_get32(buf + body_len + 4u);
    int ok = (end_magic == XV2_END_MAGIC && xvl_crc32c(buf, body_len) == stored_crc) ? 0 : -1;
    free(buf);
    if (ok == 0 && out_keys) *out_keys = n_keys;
    return ok;
}

static int cmd_encode(const char *out_path, uint32_t w, uint32_t h, uint32_t fps, uint32_t keyint, const char *in_path) {
    size_t raw = 0u;
    if (xv2_checked_raw_bytes(w, h, &raw) != 0) {
        fprintf(stderr, "invalid dimensions %ux%u (allowed 1..%u)\n", w, h, XV2_MAX_DIM);
        return 2;
    }
    int cap = xv_max_frame((int)w, (int)h);
    if (cap <= 0) {
        fprintf(stderr, "frame too large\n");
        return 2;
    }

    int is_stdin = (strcmp(in_path, "-") == 0);
    int out_is_stdout = (strcmp(out_path, "-") == 0);
    FILE *fin = is_stdin ? stdin : fopen(in_path, "rb");
    if (!fin) { perror(in_path); return 1; }

    uint32_t expected_frames = 0u;
    if (!is_stdin) {
        if (xv2_fseek64(fin, 0, SEEK_END) != 0) { fclose(fin); return 1; }
        int64_t fsz = xv2_ftell64(fin);
        if (fsz <= 0 || ((uint64_t)fsz % (uint64_t)raw) != 0u) {
            fprintf(stderr, "input size %" PRId64 " is not a positive multiple of frame size %zu\n", fsz, raw);
            fclose(fin);
            return 2;
        }
        uint64_t nf = (uint64_t)fsz / (uint64_t)raw;
        if (nf > (uint64_t)UINT32_MAX) {
            fprintf(stderr, "too many frames %" PRIu64 "\n", nf);
            fclose(fin);
            return 2;
        }
        expected_frames = (uint32_t)nf;
        if (xv2_fseek64(fin, 0, SEEK_SET) != 0) { fclose(fin); return 1; }
    }

    FILE *fout = out_is_stdout ? stdout : fopen(out_path, "wb");
    if (!fout) { perror(out_path); if (!is_stdin) fclose(fin); return 1; }

    xv2_header_t hdr = {w, h, fps, keyint, expected_frames};
    uint8_t hbuf[XV2_HEADER_BYTES];
    xv2_encode_header(&hdr, hbuf);
    if (fwrite(hbuf, 1, XV2_HEADER_BYTES, fout) != XV2_HEADER_BYTES) {
        if (!is_stdin) fclose(fin);
        if (!out_is_stdout) fclose(fout);
        return 1;
    }

    uint32_t keys_cap = expected_frames > 0u ? (expected_frames / (keyint ? keyint : 1u) + 2u) : 64u;
    uint8_t *cur = (uint8_t *)malloc(raw);
    uint8_t *prev = (uint8_t *)malloc(raw);
    uint8_t *pkt = (uint8_t *)malloc((size_t)cap);
    xv2_seek_entry_t *keys = (xv2_seek_entry_t *)malloc((size_t)keys_cap * sizeof(xv2_seek_entry_t));
    xv_ctx *ctx = xv_ctx_create();
    if (!cur || !prev || !pkt || !keys || !ctx) {
        free(cur); free(prev); free(pkt); free(keys); xv_ctx_destroy(ctx);
        if (!is_stdin) fclose(fin);
        if (!out_is_stdout) fclose(fout);
        return 1;
    }

    uint32_t n_frames = 0u;
    uint32_t n_keys = 0u;
    uint64_t offset = XV2_HEADER_BYTES;
    uint64_t total_comp = 0u;
    uint32_t counts[10] = {0};
    int rc = 0;

    for (;;) {
        if (!is_stdin && n_frames >= expected_frames) break;
        int rr = read_frame_eof(fin, cur, raw);
        if (rr == 0) break;
        if (rr < 0) {
            fprintf(stderr, "truncated frame %u (expected %zu bytes)\n", n_frames, raw);
            rc = 2;
            break;
        }
        int is_key = (n_frames == 0u) || (keyint > 0u && (n_frames % keyint) == 0u);
        if (is_key) {
            if (n_keys >= keys_cap) {
                if (keys_cap > UINT32_MAX / 2u) { rc = 1; break; }
                uint32_t ncap = keys_cap * 2u;
                xv2_seek_entry_t *nk = (xv2_seek_entry_t *)realloc(keys, (size_t)ncap * sizeof(xv2_seek_entry_t));
                if (!nk) { rc = 1; break; }
                keys = nk;
                keys_cap = ncap;
            }
            keys[n_keys].frame_idx = n_frames;
            keys[n_keys].offset = offset;
            n_keys++;
        }
        int n = xv_encode_frame_v2_ctx(ctx, cur, (int)w, (int)h, is_key ? NULL : prev, pkt, cap);
        if (n <= 0) { rc = 1; break; }
        xvl_header_t xh;
        xvl_seal_tile(pkt, (uint32_t)n, &xh);
        uint8_t xbuf[XVL_HEADER_BYTES];
        xv2_encode_xvl(&xh, xbuf);
        if (fwrite(xbuf, 1, XVL_HEADER_BYTES, fout) != XVL_HEADER_BYTES ||
            fwrite(pkt, 1, (size_t)n, fout) != (size_t)n) {
            rc = 1; break;
        }
        offset += XVL_HEADER_BYTES + (uint64_t)n;
        total_comp += (uint64_t)n;
        if (pkt[0] < 10u) counts[pkt[0]]++;
        uint8_t *tmp = prev; prev = cur; cur = tmp;
        n_frames++;
    }

    if (rc == 0 && n_frames == 0u) {
        fprintf(stderr, "no frames read from input\n");
        rc = 2;
    }
    if (rc == 0) {
        rc = xv2_write_index(fout, offset, keys, n_keys);
    }
    if (rc == 0 && is_stdin && !out_is_stdout) {
        hdr.n_frames = n_frames;
        xv2_encode_header(&hdr, hbuf);
        if (xv2_fseek64(fout, 0, SEEK_SET) != 0 || fwrite(hbuf, 1, XV2_HEADER_BYTES, fout) != XV2_HEADER_BYTES) {
            fprintf(stderr, "failed to patch XV2 header frame count (output must be seekable)\n");
            rc = 1;
        }
    }
    if (out_is_stdout) {
        if (fflush(fout) != 0 && rc == 0) rc = 1;
    } else if (fclose(fout) != 0 && rc == 0) {
        rc = 1;
    }
    if (rc == 0) {
        FILE *logfp = out_is_stdout ? stderr : stdout;
        double pct = 100.0 * (double)total_comp / (double)((uint64_t)n_frames * raw);
        fprintf(logfp, "ENCODED %s: %ux%u %u frames (%u keys) -> %" PRIu64 " B payload (%.2f%% raw) types={",
                out_path, w, h, n_frames, n_keys, total_comp, pct);
        int first = 1;
        for (uint8_t t = 0; t < 10u; t++) {
            if (counts[t]) {
                fprintf(logfp, "%s%s:%u", first ? "" : ", ", type_name(t), counts[t]);
                first = 0;
            }
        }
        fprintf(logfp, "}\n");
    }

    free(cur); free(prev); free(pkt); free(keys); xv_ctx_destroy(ctx);
    if (!is_stdin) fclose(fin);
    return rc;
}

static int cmd_info_or_verify(const char *path, int do_verify, const char *dec_out_path) {
    int in_is_stdin = (strcmp(path, "-") == 0);
    int out_is_stdout = (dec_out_path != NULL && strcmp(dec_out_path, "-") == 0);
    FILE *fp = in_is_stdin ? stdin : fopen(path, "rb");
    if (!fp) { perror(path); return 1; }
    uint8_t hbuf[XV2_HEADER_BYTES];
    if (read_exact(fp, hbuf, XV2_HEADER_BYTES) != 0) {
        fprintf(stderr, "truncated header\n");
        if (!in_is_stdin) fclose(fp);
        return 1;
    }
    xv2_header_t hdr;
    int hrc = xv2_decode_header(hbuf, &hdr);
    if (hrc != 0) {
        fprintf(stderr, "invalid XV2 header (rc=%d)\n", hrc);
        if (!in_is_stdin) fclose(fp);
        return 1;
    }

    xv2_seek_entry_t *keys = NULL;
    uint32_t n_keys = 0u;
    int has_idx = 0;
    if (!in_is_stdin) {
        has_idx = (xv2_read_index(fp, &keys, &n_keys) >= 0);
    }

    if (!do_verify && !dec_out_path) {
        printf("XV2 %s: %ux%u fps=%u keyint=%u frames=%u index_keys=%u (%s)\n",
               path, hdr.width, hdr.height, hdr.fps, hdr.keyint, hdr.n_frames,
               n_keys, in_is_stdin ? "stream" : (has_idx ? "CRC OK" : "absent/invalid"));
        free(keys);
        if (!in_is_stdin) fclose(fp);
        return 0;
    }

    if (!in_is_stdin && xv2_fseek64(fp, (int64_t)XV2_HEADER_BYTES, SEEK_SET) != 0) {
        free(keys); fclose(fp); return 1;
    }
    size_t raw = 0u;
    if (xv2_checked_raw_bytes(hdr.width, hdr.height, &raw) != 0) {
        free(keys);
        if (!in_is_stdin) fclose(fp);
        return 1;
    }
    uint8_t *cur = (uint8_t *)malloc(raw);
    uint8_t *prev = (uint8_t *)malloc(raw);
    xv_ctx *ctx = xv_ctx_create();
    FILE *fout = dec_out_path ? (out_is_stdout ? stdout : fopen(dec_out_path, "wb")) : NULL;
    if (!cur || !prev || !ctx || (dec_out_path && !fout)) {
        free(cur); free(prev); xv_ctx_destroy(ctx); free(keys);
        if (fout && !out_is_stdout) fclose(fout);
        if (!in_is_stdin) fclose(fp);
        return 1;
    }

    int rc = 0;
    int stream_frames = (hdr.n_frames == 0u);
    uint32_t bad_crc = 0u;
    uint32_t decoded = 0u;
    uint32_t counts[10] = {0};
    for (uint32_t i = 0; stream_frames || i < hdr.n_frames; i++) {
        uint8_t xbuf[XVL_HEADER_BYTES];
        xvl_header_t xh;
        size_t got4 = fread(xbuf, 1, 4u, fp);
        if (got4 == 0u && feof(fp)) {
            if (stream_frames && decoded > 0u) break;
            fprintf(stderr, "frame %u: unexpected EOF\n", i);
            rc = 1; break;
        }
        if (got4 != 4u) {
            fprintf(stderr, "frame %u: truncated record header\n", i);
            rc = 1; break;
        }
        if (stream_frames && xv2_get32(xbuf) == XV2_IDX_MAGIC) {
            if (verify_idx1_stream(fp, xbuf, &n_keys) != 0) {
                fprintf(stderr, "stream IDX1 footer CRC/magic check failed\n");
                rc = 1;
            }
            break;
        }
        if (read_exact(fp, xbuf + 4u, XVL_HEADER_BYTES - 4u) != 0 ||
            xvl_inspect_header(xbuf, XVL_HEADER_BYTES, &xh) != XVL_INSPECT_OK) {
            fprintf(stderr, "frame %u: bad XVL1 header\n", i);
            rc = 1; break;
        }
        uint8_t *pkt = (uint8_t *)malloc(xh.tile_len);
        if (!pkt || read_exact(fp, pkt, xh.tile_len) != 0) {
            fprintf(stderr, "frame %u: truncated payload\n", i);
            free(pkt); rc = 1; break;
        }
        if (xvl_verify_tile(pkt, &xh) != 0) {
            fprintf(stderr, "frame %u: CRC32C mismatch (len=%u)\n", i, xh.tile_len);
            bad_crc++; free(pkt); rc = 1; break;
        }
        if (pkt[0] < 10u) counts[pkt[0]]++;
        int is_intra = (pkt[0] == 0u || pkt[0] == 2u || pkt[0] == 5u || pkt[0] == 7u);
        if (xv_decode_frame_ctx(ctx, pkt, (int)xh.tile_len, (int)hdr.width, (int)hdr.height,
                                (i == 0u || is_intra) ? NULL : prev, cur) != 0) {
            fprintf(stderr, "frame %u: decode failed (type=%u)\n", i, pkt[0]);
            free(pkt); rc = 1; break;
        }
        free(pkt);
        if (fout && fwrite(cur, 1, raw, fout) != raw) { rc = 1; break; }
        uint8_t *tmp = prev; prev = cur; cur = tmp;
        decoded++;
    }
    if (rc == 0 && stream_frames && decoded == 0u) {
        fprintf(stderr, "no frames decoded from stream\n");
        rc = 1;
    }

    if (fout) {
        if (out_is_stdout) {
            if (fflush(fout) != 0 && rc == 0) rc = 1;
        } else if (fclose(fout) != 0 && rc == 0) {
            rc = 1;
        }
    }
    if (rc == 0) {
        FILE *logfp = out_is_stdout ? stderr : stdout;
        if (dec_out_path) {
            fprintf(logfp, "DECODED %s -> %s: %u/%u frames bit-exact CRC OK\n",
                    path, dec_out_path, decoded, stream_frames ? decoded : hdr.n_frames);
        } else {
            fprintf(logfp, "VERIFY PASS %s: %u frames, bad_crc=%u, index_keys=%u\n",
                    path, decoded, bad_crc, n_keys);
        }
    }
    free(cur); free(prev); xv_ctx_destroy(ctx); free(keys);
    if (!in_is_stdin) fclose(fp);
    return rc;
}

static int parse_offsets(const char *s, size_t offs[4], size_t *out_k) {
    size_t k = 0u;
    const char *p = s;
    while (*p && k < 4u) {
        char *end = NULL;
        errno = 0;
        unsigned long long v = strtoull(p, &end, 10);
        if (errno != 0 || end == p) return -1;
        offs[k++] = (size_t)v;
        if (*end == '\0') { p = end; break; }
        if (*end != ',') return -1;
        p = end + 1;
    }
    if (*p != '\0' || k == 0u) return -1;
    *out_k = k;
    return 0;
}

static int cmd_heal(const char *in_path, const char *out_path, uint32_t target_idx, const char *off_str) {
    size_t offs[4];
    size_t k = 0u;
    if (parse_offsets(off_str, offs, &k) != 0) {
        fprintf(stderr, "invalid offsets list (expected 1..4 comma-separated integers)\n");
        return 2;
    }
    FILE *fin = fopen(in_path, "rb");
    if (!fin) { perror(in_path); return 1; }
    if (xv2_fseek64(fin, 0, SEEK_END) != 0) { fclose(fin); return 1; }
    int64_t fsz_l = xv2_ftell64(fin);
    if (fsz_l < (int64_t)XV2_HEADER_BYTES || (uint64_t)fsz_l > (uint64_t)SIZE_MAX) { fclose(fin); return 1; }
    size_t fsz = (size_t)fsz_l;
    if (xv2_fseek64(fin, 0, SEEK_SET) != 0) { fclose(fin); return 1; }
    uint8_t *file_buf = (uint8_t *)malloc(fsz);
    if (!file_buf || read_exact(fin, file_buf, fsz) != 0) {
        free(file_buf); fclose(fin); return 1;
    }
    fclose(fin);

    xv2_header_t hdr;
    if (xv2_decode_header(file_buf, &hdr) != 0 || target_idx >= hdr.n_frames) {
        fprintf(stderr, "bad header or frame_idx out of range\n");
        free(file_buf); return 1;
    }
    size_t pos = XV2_HEADER_BYTES;
    int healed = 0;
    for (uint32_t i = 0; i < hdr.n_frames; i++) {
        xvl_header_t xh;
        if (XVL_HEADER_BYTES > fsz - pos ||
            xvl_inspect_header(file_buf + pos, fsz - pos, &xh) != XVL_INSPECT_OK ||
            xh.tile_len > fsz - pos - XVL_HEADER_BYTES) {
            fprintf(stderr, "corrupt container near frame %u\n", i);
            free(file_buf); return 1;
        }
        uint8_t *pkt = file_buf + pos + XVL_HEADER_BYTES;
        if (i == target_idx) {
            if (xvl_heal_at(pkt, &xh, offs, k) != 0) {
                fprintf(stderr, "heal failed on frame %u (k=%zu)\n", i, k);
                free(file_buf); return 1;
            }
            healed = 1;
            break;
        }
        pos += XVL_HEADER_BYTES + xh.tile_len;
    }
    if (!healed) { free(file_buf); return 1; }
    FILE *fout = fopen(out_path, "wb");
    if (!fout) { perror(out_path); free(file_buf); return 1; }
    int ok = (fwrite(file_buf, 1, fsz, fout) == fsz) ? 0 : 1;
    if (fclose(fout) != 0) ok = 1;
    free(file_buf);
    if (ok == 0) printf("HEAL PASS frame=%u k=%zu -> %s\n", target_idx, k, out_path);
    return ok;
}

static int cmd_seek(const char *in_path, uint32_t target_idx, const char *out_path) {
    int out_is_stdout = (strcmp(out_path, "-") == 0);
    FILE *fp = fopen(in_path, "rb");
    if (!fp) { perror(in_path); return 1; }
    uint8_t hbuf[XV2_HEADER_BYTES];
    if (read_exact(fp, hbuf, XV2_HEADER_BYTES) != 0) {
        fprintf(stderr, "truncated header\n"); fclose(fp); return 1;
    }
    xv2_header_t hdr;
    if (xv2_decode_header(hbuf, &hdr) != 0 || target_idx >= hdr.n_frames) {
        fprintf(stderr, "invalid XV2 header or frame_idx %u out of range\n", target_idx);
        fclose(fp); return 2;
    }
    xv2_seek_entry_t *keys = NULL;
    uint32_t n_keys = 0u;
    xv2_seek_entry_t start = {0u, XV2_HEADER_BYTES};
    int used_idx = 0;
    if (xv2_read_index(fp, &keys, &n_keys) > 0 &&
        xv2_seek_keyframe(keys, n_keys, target_idx, &start) == 0) {
        used_idx = 1;
    }
    free(keys);
    if (start.offset > (uint64_t)INT64_MAX || xv2_fseek64(fp, (int64_t)start.offset, SEEK_SET) != 0) {
        fclose(fp); return 1;
    }

    size_t raw = 0u;
    if (xv2_checked_raw_bytes(hdr.width, hdr.height, &raw) != 0) {
        fclose(fp); return 1;
    }
    uint8_t *cur = (uint8_t *)malloc(raw);
    uint8_t *prev = (uint8_t *)malloc(raw);
    xv_ctx *ctx = xv_ctx_create();
    if (!cur || !prev || !ctx) {
        free(cur); free(prev); xv_ctx_destroy(ctx); fclose(fp); return 1;
    }

    int rc = 0;
    uint8_t last_type = 0u;
    for (uint32_t i = start.frame_idx; i <= target_idx; i++) {
        uint8_t xbuf[XVL_HEADER_BYTES];
        xvl_header_t xh;
        if (read_exact(fp, xbuf, XVL_HEADER_BYTES) != 0 ||
            xvl_inspect_header(xbuf, XVL_HEADER_BYTES, &xh) != XVL_INSPECT_OK) {
            fprintf(stderr, "frame %u: bad XVL1 header\n", i); rc = 1; break;
        }
        uint8_t *pkt = (uint8_t *)malloc(xh.tile_len);
        if (!pkt || read_exact(fp, pkt, xh.tile_len) != 0) {
            fprintf(stderr, "frame %u: truncated payload\n", i); free(pkt); rc = 1; break;
        }
        if (xvl_verify_tile(pkt, &xh) != 0) {
            fprintf(stderr, "frame %u: CRC32C mismatch\n", i); free(pkt); rc = 1; break;
        }
        last_type = pkt[0];
        int is_intra = (pkt[0] == 0u || pkt[0] == 2u || pkt[0] == 5u || pkt[0] == 7u);
        if (xv_decode_frame_ctx(ctx, pkt, (int)xh.tile_len, (int)hdr.width, (int)hdr.height,
                                (i == start.frame_idx || is_intra) ? NULL : prev, cur) != 0) {
            fprintf(stderr, "frame %u: decode failed (type=%u)\n", i, pkt[0]);
            free(pkt); rc = 1; break;
        }
        free(pkt);
        if (i < target_idx) {
            uint8_t *tmp = prev; prev = cur; cur = tmp;
        }
    }

    if (rc == 0) {
        FILE *fout = out_is_stdout ? stdout : fopen(out_path, "wb");
        if (!fout || fwrite(cur, 1, raw, fout) != raw ||
            (out_is_stdout ? fflush(fout) != 0 : fclose(fout) != 0)) {
            if (fout && !out_is_stdout) fclose(fout);
            perror(out_path);
            rc = 1;
        } else {
            fprintf(out_is_stdout ? stderr : stdout,
                    "SEEK PASS frame=%u from_key=%u (%s, type=%s) -> %s (%zu B)\n",
                    target_idx, start.frame_idx, used_idx ? "IDX1" : "linear",
                    type_name(last_type), out_path, raw);
        }
    }
    free(cur); free(prev); xv_ctx_destroy(ctx); fclose(fp);
    return rc;
}

static int read_next_decoded(FILE *fp, xv_ctx *ctx, const xv2_header_t *hdr, uint32_t idx,
                             uint8_t *prev, uint8_t *cur) {
    uint8_t xbuf[XVL_HEADER_BYTES];
    xvl_header_t xh;
    if (read_exact(fp, xbuf, XVL_HEADER_BYTES) != 0 ||
        xvl_inspect_header(xbuf, XVL_HEADER_BYTES, &xh) != XVL_INSPECT_OK) {
        return -1;
    }
    uint8_t *pkt = (uint8_t *)malloc(xh.tile_len);
    if (!pkt || read_exact(fp, pkt, xh.tile_len) != 0) { free(pkt); return -1; }
    if (xvl_verify_tile(pkt, &xh) != 0) { free(pkt); return -2; }
    int is_intra = (pkt[0] == 0u || pkt[0] == 2u || pkt[0] == 5u || pkt[0] == 7u);
    int rc = xv_decode_frame_ctx(ctx, pkt, (int)xh.tile_len, (int)hdr->width, (int)hdr->height,
                                 (idx == 0u || is_intra) ? NULL : prev, cur);
    free(pkt);
    return rc;
}

static int cmd_diff(const char *path_a, const char *path_b) {
    FILE *fa = fopen(path_a, "rb"), *fb = fopen(path_b, "rb");
    if (!fa || !fb) {
        if (fa) fclose(fa); else perror(path_a);
        if (fb) fclose(fb); else perror(path_b);
        return 1;
    }
    uint8_t ha_b[XV2_HEADER_BYTES], hb_b[XV2_HEADER_BYTES];
    xv2_header_t ha, hb;
    if (read_exact(fa, ha_b, XV2_HEADER_BYTES) != 0 || read_exact(fb, hb_b, XV2_HEADER_BYTES) != 0 ||
        xv2_decode_header(ha_b, &ha) != 0 || xv2_decode_header(hb_b, &hb) != 0) {
        fprintf(stderr, "invalid XV2 header\n"); fclose(fa); fclose(fb); return 1;
    }
    if (ha.width != hb.width || ha.height != hb.height || ha.n_frames != hb.n_frames) {
        printf("DIFF FAIL metadata: %ux%ux%u vs %ux%ux%u\n",
               ha.width, ha.height, ha.n_frames, hb.width, hb.height, hb.n_frames);
        fclose(fa); fclose(fb); return 1;
    }
    size_t raw = 0u;
    if (xv2_checked_raw_bytes(ha.width, ha.height, &raw) != 0) {
        fclose(fa); fclose(fb); return 1;
    }
    uint8_t *ca = (uint8_t *)malloc(raw), *pa = (uint8_t *)malloc(raw);
    uint8_t *cb = (uint8_t *)malloc(raw), *pb = (uint8_t *)malloc(raw);
    xv_ctx *ctxa = xv_ctx_create(), *ctxb = xv_ctx_create();
    if (!ca || !pa || !cb || !pb || !ctxa || !ctxb) {
        free(ca); free(pa); free(cb); free(pb); xv_ctx_destroy(ctxa); xv_ctx_destroy(ctxb);
        fclose(fa); fclose(fb); return 1;
    }
    int rc = 0;
    uint32_t diff_frames = 0u;
    for (uint32_t i = 0; i < ha.n_frames; i++) {
        if (read_next_decoded(fa, ctxa, &ha, i, pa, ca) != 0 ||
            read_next_decoded(fb, ctxb, &hb, i, pb, cb) != 0) {
            fprintf(stderr, "frame %u: CRC or decode error\n", i); rc = 1; break;
        }
        if (memcmp(ca, cb, raw) != 0) {
            size_t changed_px = 0u;
            uint32_t x0 = ha.width, y0 = ha.height, x1 = 0u, y1 = 0u;
            for (uint32_t y = 0; y < ha.height; y++) {
                for (uint32_t x = 0; x < ha.width; x++) {
                    size_t o = ((size_t)y * ha.width + x) * 3u;
                    if (ca[o] != cb[o] || ca[o + 1u] != cb[o + 1u] || ca[o + 2u] != cb[o + 2u]) {
                        changed_px++;
                        if (x < x0) x0 = x;
                        if (y < y0) y0 = y;
                        if (x > x1) x1 = x;
                        if (y > y1) y1 = y;
                    }
                }
            }
            if (diff_frames == 0u) {
                printf("DIFF MISMATCH frame=%u changed_px=%zu bbox=[%u,%u,%u,%u]\n",
                       i, changed_px, x0, y0, x1, y1);
            }
            diff_frames++;
        }
        uint8_t *ta = pa; pa = ca; ca = ta;
        uint8_t *tb = pb; pb = cb; cb = tb;
    }
    free(ca); free(pa); free(cb); free(pb); xv_ctx_destroy(ctxa); xv_ctx_destroy(ctxb);
    fclose(fa); fclose(fb);
    if (rc == 0 && diff_frames == 0u) {
        printf("DIFF PASS: %u/%u frames bit-exact (memcmp=0)\n", ha.n_frames, ha.n_frames);
        return 0;
    }
    return 1;
}

static int cmd_selftest(void) {
    const uint32_t W = 64u, H = 48u, N = 5u;
    size_t raw = (size_t)W * (size_t)H * 3u;
    uint8_t *rgb = (uint8_t *)malloc(raw * N);
    uint8_t *dec = (uint8_t *)malloc(raw * N);
    if (!rgb || !dec) { free(rgb); free(dec); return 1; }
    for (uint32_t f = 0; f < N; f++) {
        for (uint32_t y = 0; y < H; y++) {
            for (uint32_t x = 0; x < W; x++) {
                size_t o = (size_t)f * raw + ((size_t)y * W + x) * 3u;
                rgb[o] = (uint8_t)((y < 10u) ? 20u : ((x + f * 3u) & 0xF0u));
                rgb[o + 1u] = (uint8_t)((y < 10u) ? 35u : 200u);
                rgb[o + 2u] = (uint8_t)((y < 10u) ? 60u : 240u);
            }
        }
    }
    const char *f_raw = "/tmp/xv2_cli_st.rgb";
    const char *f_xv2 = "/tmp/xv2_cli_st.xv2";
    const char *f_bad = "/tmp/xv2_cli_st_bad.xv2";
    const char *f_fix = "/tmp/xv2_cli_st_fix.xv2";
    const char *f_out = "/tmp/xv2_cli_st_out.rgb";
    const char *f_sk  = "/tmp/xv2_cli_st_seek.rgb";
    FILE *fp = fopen(f_raw, "wb");
    if (!fp || fwrite(rgb, 1, raw * N, fp) != raw * N) { if (fp) fclose(fp); free(rgb); free(dec); return 1; }
    fclose(fp);

    int rc = cmd_encode(f_xv2, W, H, 30u, 3u, f_raw);
    if (rc == 0) rc = cmd_info_or_verify(f_xv2, 1, NULL);
    /* Inject 3-byte fault into frame 0 and heal it back */
    if (rc == 0) {
        FILE *fi = fopen(f_xv2, "rb");
        if (!fi) rc = 1;
        else {
            if (xv2_fseek64(fi, 0, SEEK_END) != 0) rc = 1;
            int64_t sz = (rc == 0) ? xv2_ftell64(fi) : -1;
            if (sz <= (int64_t)(XV2_HEADER_BYTES + XVL_HEADER_BYTES + 12u) ||
                xv2_fseek64(fi, 0, SEEK_SET) != 0) rc = 1;
            uint8_t *buf = (rc == 0) ? (uint8_t *)malloc((size_t)sz) : NULL;
            if (!buf || read_exact(fi, buf, (size_t)sz) != 0) rc = 1;
            else {
                buf[XV2_HEADER_BYTES + XVL_HEADER_BYTES + 2u] ^= 0x5Au;
                buf[XV2_HEADER_BYTES + XVL_HEADER_BYTES + 7u] ^= 0xA5u;
                buf[XV2_HEADER_BYTES + XVL_HEADER_BYTES + 11u] ^= 0x33u;
                FILE *fo = fopen(f_bad, "wb");
                if (!fo || fwrite(buf, 1, (size_t)sz, fo) != (size_t)sz) rc = 1;
                if (fo && fclose(fo) != 0) rc = 1;
            }
            free(buf);
            fclose(fi);
        }
    }
    if (rc == 0) rc = cmd_heal(f_bad, f_fix, 0u, "2,7,11");
    if (rc == 0) rc = cmd_info_or_verify(f_fix, 1, f_out);
    if (rc == 0) {
        FILE *fo = fopen(f_out, "rb");
        if (!fo || read_exact(fo, dec, raw * N) != 0 || memcmp(rgb, dec, raw * N) != 0) rc = 1;
        if (fo) fclose(fo);
    }
    if (rc == 0) rc = cmd_seek(f_fix, 4u, f_sk);
    if (rc == 0) {
        FILE *fs = fopen(f_sk, "rb");
        if (!fs || read_exact(fs, dec, raw) != 0 || memcmp(rgb + 4u * raw, dec, raw) != 0) rc = 1;
        if (fs) fclose(fs);
    }
    if (rc == 0) rc = cmd_diff(f_xv2, f_fix);
    remove(f_raw); remove(f_xv2); remove(f_bad); remove(f_fix); remove(f_out); remove(f_sk);
    free(rgb); free(dec);
    if (rc == 0) printf("SELFTEST PASS: encode -> verify -> 3B corrupt -> heal -> decode -> seek -> diff memcmp=0\n");
    return rc;
}

int main(int argc, char **argv) {
    if (argc < 2) {
        fprintf(stderr,
                "usage:\n"
                "  %s info   <file.xv2|->\n"
                "  %s verify <file.xv2|->\n"
                "  %s encode <out.xv2|-> <w> <h> <fps> <keyint> <in.rgb24|->\n"
                "  %s decode <in.xv2|-> <out.rgb24|->\n"
                "  %s seek   <in.xv2> <frame_idx> <out.rgb24|->\n"
                "  %s diff   <a.xv2> <b.xv2>\n"
                "  %s heal   <in.xv2> <out.xv2> <frame_idx> <o1[,o2[,o3[,o4]]]>\n"
                "  %s selftest\n",
                argv[0], argv[0], argv[0], argv[0], argv[0], argv[0], argv[0], argv[0]);
        return 2;
    }
    const char *cmd = argv[1];
    if (strcmp(cmd, "selftest") == 0) return cmd_selftest();
    if (strcmp(cmd, "info") == 0 && argc == 3) return cmd_info_or_verify(argv[2], 0, NULL);
    if (strcmp(cmd, "verify") == 0 && argc == 3) return cmd_info_or_verify(argv[2], 1, NULL);
    if (strcmp(cmd, "decode") == 0 && argc == 4) return cmd_info_or_verify(argv[2], 1, argv[3]);
    if (strcmp(cmd, "seek") == 0 && argc == 5) {
        uint32_t idx = 0u;
        if (parse_u32_strict(argv[3], &idx) != 0) { fprintf(stderr, "invalid frame_idx\n"); return 2; }
        return cmd_seek(argv[2], idx, argv[4]);
    }
    if (strcmp(cmd, "diff") == 0 && argc == 4) return cmd_diff(argv[2], argv[3]);
    if (strcmp(cmd, "encode") == 0 && argc == 8) {
        uint32_t w = 0u, h = 0u, fps = 0u, keyint = 0u;
        if (parse_u32_strict(argv[3], &w) != 0 || parse_u32_strict(argv[4], &h) != 0 ||
            parse_u32_strict(argv[5], &fps) != 0 || parse_u32_strict(argv[6], &keyint) != 0) {
            fprintf(stderr, "invalid numeric encode arguments\n");
            return 2;
        }
        return cmd_encode(argv[2], w, h, fps, keyint, argv[7]);
    }
    if (strcmp(cmd, "heal") == 0 && argc == 6) {
        uint32_t idx = 0u;
        if (parse_u32_strict(argv[4], &idx) != 0) { fprintf(stderr, "invalid frame_idx\n"); return 2; }
        return cmd_heal(argv[2], argv[3], idx, argv[5]);
    }
    fprintf(stderr, "invalid arguments\n");
    return 2;
}
