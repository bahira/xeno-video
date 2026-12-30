/*
 * xeno_video_cli.c — Standalone zero-dependency CLI for .xv2 containers.
 *
 * Subcommands:
 *   xeno_video_cli info   <file.xv2>
 *   xeno_video_cli verify <file.xv2>
 *   xeno_video_cli encode <out.xv2> <w> <h> <fps> <keyint> <in.rgb24>
 *   xeno_video_cli decode <in.xv2> <out.rgb24>
 *   xeno_video_cli heal   <in.xv2> <out.xv2> <frame_idx> <off1[,off2[,off3[,off4]]]>
 *   xeno_video_cli selftest
 */
#define _POSIX_C_SOURCE 200809L
#include "xeno_video.h"
#include "xeno_xv2_container.h"

#include <errno.h>
#include <inttypes.h>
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

static int cmd_encode(const char *out_path, uint32_t w, uint32_t h, uint32_t fps, uint32_t keyint, const char *in_path) {
    if (w == 0u || h == 0u || w > 16384u || h > 16384u) {
        fprintf(stderr, "invalid dimensions %ux%u\n", w, h);
        return 2;
    }
    size_t raw = (size_t)w * (size_t)h * 3u;
    int cap = xv_max_frame((int)w, (int)h);
    if (cap <= 0) {
        fprintf(stderr, "frame too large\n");
        return 2;
    }

    FILE *fin = fopen(in_path, "rb");
    if (!fin) { perror(in_path); return 1; }
    if (fseek(fin, 0, SEEK_END) != 0) { fclose(fin); return 1; }
    long fsz = ftell(fin);
    if (fsz <= 0 || ((size_t)fsz % raw) != 0u) {
        fprintf(stderr, "input size %ld is not a positive multiple of frame size %zu\n", fsz, raw);
        fclose(fin);
        return 2;
    }
    uint32_t n_frames = (uint32_t)((size_t)fsz / raw);
    rewind(fin);

    FILE *fout = fopen(out_path, "wb");
    if (!fout) { perror(out_path); fclose(fin); return 1; }

    xv2_header_t hdr = {w, h, fps, keyint, n_frames};
    uint8_t hbuf[XV2_HEADER_BYTES];
    xv2_encode_header(&hdr, hbuf);
    if (fwrite(hbuf, 1, XV2_HEADER_BYTES, fout) != XV2_HEADER_BYTES) {
        fclose(fin); fclose(fout); return 1;
    }

    uint8_t *cur = (uint8_t *)malloc(raw);
    uint8_t *prev = (uint8_t *)malloc(raw);
    uint8_t *pkt = (uint8_t *)malloc((size_t)cap);
    xv2_seek_entry_t *keys = (xv2_seek_entry_t *)malloc((size_t)n_frames * sizeof(xv2_seek_entry_t));
    xv_ctx *ctx = xv_ctx_create();
    if (!cur || !prev || !pkt || !keys || !ctx) {
        free(cur); free(prev); free(pkt); free(keys); xv_ctx_destroy(ctx);
        fclose(fin); fclose(fout); return 1;
    }

    uint32_t n_keys = 0u;
    uint64_t offset = XV2_HEADER_BYTES;
    uint64_t total_comp = 0u;
    uint32_t counts[10] = {0};
    int rc = 0;

    for (uint32_t i = 0; i < n_frames; i++) {
        if (read_exact(fin, cur, raw) != 0) { rc = 1; break; }
        int is_key = (i == 0u) || (keyint > 0u && (i % keyint) == 0u);
        if (is_key) {
            keys[n_keys].frame_idx = i;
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
    }

    if (rc == 0) {
        rc = xv2_write_index(fout, offset, keys, n_keys);
    }
    if (rc == 0) {
        double pct = 100.0 * (double)total_comp / (double)((uint64_t)n_frames * raw);
        printf("ENCODED %s: %ux%u %u frames (%u keys) -> %" PRIu64 " B payload (%.2f%% raw) types={",
               out_path, w, h, n_frames, n_keys, total_comp, pct);
        int first = 1;
        for (uint8_t t = 0; t < 10u; t++) {
            if (counts[t]) {
                printf("%s%s:%u", first ? "" : ", ", type_name(t), counts[t]);
                first = 0;
            }
        }
        printf("}\n");
    }

    free(cur); free(prev); free(pkt); free(keys); xv_ctx_destroy(ctx);
    fclose(fin); fclose(fout);
    return rc;
}

static int cmd_info_or_verify(const char *path, int do_verify, const char *dec_out_path) {
    FILE *fp = fopen(path, "rb");
    if (!fp) { perror(path); return 1; }
    uint8_t hbuf[XV2_HEADER_BYTES];
    if (read_exact(fp, hbuf, XV2_HEADER_BYTES) != 0) {
        fprintf(stderr, "truncated header\n");
        fclose(fp);
        return 1;
    }
    xv2_header_t hdr;
    int hrc = xv2_decode_header(hbuf, &hdr);
    if (hrc != 0) {
        fprintf(stderr, "invalid XV2 header (rc=%d)\n", hrc);
        fclose(fp);
        return 1;
    }

    xv2_seek_entry_t *keys = NULL;
    uint32_t n_keys = 0u;
    int has_idx = (xv2_read_index(fp, &keys, &n_keys) >= 0);

    if (!do_verify && !dec_out_path) {
        printf("XV2 %s: %ux%u fps=%u keyint=%u frames=%u index_keys=%u (%s)\n",
               path, hdr.width, hdr.height, hdr.fps, hdr.keyint, hdr.n_frames,
               n_keys, has_idx ? "CRC OK" : "absent/invalid");
        free(keys);
        fclose(fp);
        return 0;
    }

    if (fseek(fp, XV2_HEADER_BYTES, SEEK_SET) != 0) {
        free(keys); fclose(fp); return 1;
    }
    size_t raw = (size_t)hdr.width * (size_t)hdr.height * 3u;
    uint8_t *cur = (uint8_t *)malloc(raw);
    uint8_t *prev = (uint8_t *)malloc(raw);
    xv_ctx *ctx = xv_ctx_create();
    FILE *fout = dec_out_path ? fopen(dec_out_path, "wb") : NULL;
    if (!cur || !prev || !ctx || (dec_out_path && !fout)) {
        free(cur); free(prev); xv_ctx_destroy(ctx); free(keys);
        if (fout) fclose(fout);
        fclose(fp);
        return 1;
    }

    int rc = 0;
    uint32_t bad_crc = 0u;
    uint32_t counts[10] = {0};
    for (uint32_t i = 0; i < hdr.n_frames; i++) {
        uint8_t xbuf[XVL_HEADER_BYTES];
        xvl_header_t xh;
        if (read_exact(fp, xbuf, XVL_HEADER_BYTES) != 0 ||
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
    }

    if (rc == 0) {
        if (dec_out_path) {
            printf("DECODED %s -> %s: %u/%u frames bit-exact CRC OK\n",
                   path, dec_out_path, hdr.n_frames, hdr.n_frames);
        } else {
            printf("VERIFY PASS %s: %u frames, bad_crc=%u, index_keys=%u\n",
                   path, hdr.n_frames, bad_crc, n_keys);
        }
    }
    free(cur); free(prev); xv_ctx_destroy(ctx); free(keys);
    if (fout) fclose(fout);
    fclose(fp);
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
    if (fseek(fin, 0, SEEK_END) != 0) { fclose(fin); return 1; }
    long fsz_l = ftell(fin);
    if (fsz_l < (long)XV2_HEADER_BYTES) { fclose(fin); return 1; }
    size_t fsz = (size_t)fsz_l;
    rewind(fin);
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
        if (pos + XVL_HEADER_BYTES > fsz ||
            xvl_inspect_header(file_buf + pos, fsz - pos, &xh) != XVL_INSPECT_OK ||
            pos + XVL_HEADER_BYTES + xh.tile_len > fsz) {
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
    fclose(fout);
    free(file_buf);
    if (ok == 0) printf("HEAL PASS frame=%u k=%zu -> %s\n", target_idx, k, out_path);
    return ok;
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
            fseek(fi, 0, SEEK_END);
            long sz = ftell(fi);
            rewind(fi);
            uint8_t *buf = (uint8_t *)malloc((size_t)sz);
            if (!buf || read_exact(fi, buf, (size_t)sz) != 0) rc = 1;
            else {
                buf[XV2_HEADER_BYTES + XVL_HEADER_BYTES + 2u] ^= 0x5Au;
                buf[XV2_HEADER_BYTES + XVL_HEADER_BYTES + 7u] ^= 0xA5u;
                buf[XV2_HEADER_BYTES + XVL_HEADER_BYTES + 11u] ^= 0x33u;
                FILE *fo = fopen(f_bad, "wb");
                if (!fo || fwrite(buf, 1, (size_t)sz, fo) != (size_t)sz) rc = 1;
                if (fo) fclose(fo);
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
    remove(f_raw); remove(f_xv2); remove(f_bad); remove(f_fix); remove(f_out);
    free(rgb); free(dec);
    if (rc == 0) printf("SELFTEST PASS: encode -> verify -> 3B corrupt -> heal -> decode memcmp=0\n");
    return rc;
}

int main(int argc, char **argv) {
    if (argc < 2) {
        fprintf(stderr,
                "usage:\n"
                "  %s info   <file.xv2>\n"
                "  %s verify <file.xv2>\n"
                "  %s encode <out.xv2> <w> <h> <fps> <keyint> <in.rgb24>\n"
                "  %s decode <in.xv2> <out.rgb24>\n"
                "  %s heal   <in.xv2> <out.xv2> <frame_idx> <o1[,o2[,o3[,o4]]]>\n"
                "  %s selftest\n",
                argv[0], argv[0], argv[0], argv[0], argv[0], argv[0]);
        return 2;
    }
    const char *cmd = argv[1];
    if (strcmp(cmd, "selftest") == 0) return cmd_selftest();
    if (strcmp(cmd, "info") == 0 && argc == 3) return cmd_info_or_verify(argv[2], 0, NULL);
    if (strcmp(cmd, "verify") == 0 && argc == 3) return cmd_info_or_verify(argv[2], 1, NULL);
    if (strcmp(cmd, "decode") == 0 && argc == 4) return cmd_info_or_verify(argv[2], 1, argv[3]);
    if (strcmp(cmd, "encode") == 0 && argc == 8) {
        return cmd_encode(argv[2], (uint32_t)strtoul(argv[3], NULL, 10),
                          (uint32_t)strtoul(argv[4], NULL, 10),
                          (uint32_t)strtoul(argv[5], NULL, 10),
                          (uint32_t)strtoul(argv[6], NULL, 10), argv[7]);
    }
    if (strcmp(cmd, "heal") == 0 && argc == 6) {
        return cmd_heal(argv[2], argv[3], (uint32_t)strtoul(argv[4], NULL, 10), argv[5]);
    }
    fprintf(stderr, "invalid arguments\n");
    return 2;
}
