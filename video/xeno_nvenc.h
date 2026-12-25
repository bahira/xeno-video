/*
 * XENO-VID + NVENC (H.264/HEVC hardware encode on NVIDIA GPUs)
 *
 * Small C99 API around libnvidia-encode.so (NvEncodeAPI, SDK 12.0 header) so
 * the xeno-video RGB24 frames can be hardware-encoded to H.264 Annex-B.
 *
 * Honest limits:
 *   - H.264 4:2:0: yuv2rgb/RGB->NV12 is NOT mathematically lossless; "nvx_lossless"
 *     uses H.264 High 4:4:4 Predictive + qpPrimeYZeroTransformBypassFlag (bit-exact
 *     iff the H.264 decoder honors the bypass flag; our own decoder does not
 *     implement H.264, the flag is passed to NVENC).
 *   - xeno-video's own .xv codec is untouched: NVENC is an optional side path.
 */
#ifndef XENO_NVENC_H
#define XENO_NVENC_H
#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct NvxEnc NvxEnc;

/* codec: 0=H264, 1=HEVC, 2=AV1. flags: bit0=lossless(High444)
 * Returns object or NULL (reason in last_error). */
NvxEnc *nvx_create(int w, int h, int fps, int codec, int flags, char *err, int errlen);
void    nvx_destroy(NvxEnc *e);

/* Encode an RGB24 frame to an Annex-B packet (malloc'd; *len set).
 * Returns 0 ok, <0 error. Caller frees *out. */
int nvx_encode_rgb(NvxEnc *e, const uint8_t *rgb, uint8_t **out, size_t *len,
                   int force_idr);
int nvx_width(NvxEnc *e);
int nvx_height(NvxEnc *e);
int nvx_codec(NvxEnc *e);

#ifdef __cplusplus
}
#endif
#endif
