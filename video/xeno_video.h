/*
 * xeno_video.h — Public C API for the XENO lossless RGB24 screen-capture codec.
 *
 * ABI-compatible with v1 DLL entry points (types 0-3, plus external type 4 plane
 * codec), and exposes the reentrant v2 context API (types 5/6 LZ77 and 7/8
 * LZ77 + zero-aware 5-lane GPR-only tANS-11).
 *
 * Frame wire format (little-endian):
 *   u8  type   0=I (Mode 3), 1=P (Mode 3 delta), 2=raw, 3=skip,
 *              4=P-plane (external via xv_compress_plane),
 *              5=I-LZ, 6=P-LZ, 7=I-LZT (LZ77+tANS-11), 8=P-LZT,
 *              9=P-SCRL (1D vertical scroll delta + LZ77 + tANS-11)
 *   u32 size   payload byte length
 *   payload    format-specific bytes
 */
#ifndef XENO_VIDEO_H
#define XENO_VIDEO_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct xv_ctx xv_ctx;

/* Reentrant v2 API (zero shared mutable state across contexts) */
xv_ctx *xv_ctx_create(void);
void    xv_ctx_destroy(xv_ctx *ctx);
int     xv_encode_frame_ctx(xv_ctx *ctx, const uint8_t *rgb, int w, int h,
                            const uint8_t *prev, uint8_t *out, int cap);
int     xv_encode_frame_v2_ctx(xv_ctx *ctx, const uint8_t *rgb, int w, int h,
                               const uint8_t *prev, uint8_t *out, int cap);
int     xv_decode_frame_ctx(xv_ctx *ctx, const uint8_t *in, int len, int w, int h,
                            const uint8_t *prev, uint8_t *rgb);

/* Retro-compatible v1 API (uses internal default context) */
int xv_encode_frame(const uint8_t *rgb, int w, int h,
                    const uint8_t *prev, uint8_t *out, int cap);
int xv_decode_frame(const uint8_t *in, int len, int w, int h,
                    const uint8_t *prev, uint8_t *rgb);
int xv_max_frame(int w, int h);
int xv_compress_plane(const uint8_t *plane, int w, int h, uint8_t *out, int cap);
int xv_decompress_plane(const uint8_t *in, int len, int w, int h, uint8_t *plane);

#ifdef __cplusplus
}
#endif

#endif /* XENO_VIDEO_H */
