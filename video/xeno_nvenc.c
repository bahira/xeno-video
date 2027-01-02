/*
 * XENO-VID + NVENC — H.264/HEVC/AV1 hardware encode via libnvidia-encode.so (NvEncodeAPI).
 *
 * Build (aarch64 GB10, CUDA 13.0, NVENC SDK 12 header vendored as
 * ffnvcodec_nvEncodeAPI.h):
 *   gcc -O2 -fPIC -shared -Wall -Wextra -Werror xeno_nvenc.c \
 *       -o libxeno_nvenc.so -I/usr/local/cuda/include -ldl -lcuda -pthread
 *
 * Syntax/unit check without CUDA headers installed:
 *   gcc -std=c99 -O2 -fPIC -Wall -Wextra -Werror -DNVX_CUDA_STUB -c xeno_nvenc.c
 *
 * The header is FFmpeg/nv-codec-headers n12.0.16.0 (NVENCAPI 12.0). The GB10
 * driver 580.178.04 reports NVENC API 12.0 and returns
 * NV_ENC_ERR_INVALID_VERSION (15) when given the SDK 13.1 apiVersion, so the
 * SDK 12 header must be used here.
 *
 * Honest limits:
 *   - RGB->NV12 (4:2:0) is a lossy conversion (standard BT.709-ish luma/chroma).
 *   - XORCHROMA / lossless: H.264 High 4:4:4 Predictive with
 *     qpPrimeYZeroTransformBypassFlag=1 and QP=0 passes planar G, (R-G), (B-G)
 *     frames so a bypass-compliant H.264 decoder can reconstruct bit-exact RGB.
 *     Requires NVENC caps SUPPORT_LOSSLESS_ENCODE + YUV444; falls back to NV12
 *     when caps are missing. Real GPU memcmp==0 round-trip is unverified on
 *     CPU-only hosts.
 */
#include "xeno_nvenc.h"
#include <dlfcn.h>
#include <limits.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if defined(NVX_CUDA_STUB)
typedef int CUdevice;
typedef int CUresult;
typedef struct CUctx_st *CUcontext;
#define CUDA_SUCCESS 0
#else
#include <cuda.h>
#endif
#include "ffnvcodec_nvEncodeAPI.h"

#ifdef _WIN32
#define NVX_EXPORT __declspec(dllexport)
#else
#define NVX_EXPORT __attribute__((visibility("default")))
#endif

#define NVX_MAX_DIM 16384

typedef CUresult (*cuInit_t)(unsigned);
typedef CUresult (*cuDeviceGet_t)(CUdevice *, int);
typedef CUresult (*cuCtxCreate2_t)(CUcontext *, unsigned, CUdevice);
typedef CUresult (*cuCtxGetCurrent_t)(CUcontext *);
typedef CUresult (*cuCtxSetCurrent_t)(CUcontext);
typedef CUresult (*cuMemAllocPitch_t)(uint64_t *, size_t *, size_t, size_t, unsigned);
typedef CUresult (*cuMemFree_t)(uint64_t);
typedef CUresult (*cuMemcpyHtoD_t)(uint64_t, const void *, size_t);
typedef CUresult (*cuCtxDestroy_t)(CUcontext);
typedef CUresult (*cuDevicePrimaryCtxRetain_t)(CUcontext *, CUdevice);
typedef CUresult (*cuDevicePrimaryCtxRelease_t)(CUdevice);

struct NvxEnc {
    void *nv;                 /* NV_ENCODE_API_FUNCTION_LIST */
    void *enc;                /* encoder session */
    NV_ENC_REGISTERED_PTR reg;
    NV_ENC_INPUT_PTR mapped;
    NV_ENC_OUTPUT_PTR bs;
    uint64_t dptr;
    size_t pitch;
    int w, h, codec;
    int yuv444;               /* 1: planar G,R-G,B-G (lossless), 0: NV12 */
    uint32_t frame_idx;
    uint8_t *hbuf;
    size_t hbuf_sz;
    cuMemAllocPitch_t alloc_pitch;
    cuMemFree_t mem_free;
    cuMemcpyHtoD_t htod;
    cuCtxDestroy_t ctx_destroy;
    cuDevicePrimaryCtxRelease_t pctx_release;
    CUdevice dev;
    CUcontext cu_ctx;
    int owns_pctx;
    int owns_ctx;
};

static pthread_mutex_t g_nvx_lock = PTHREAD_MUTEX_INITIALIZER;
static void *g_enc_lib = NULL;
static void *g_cuda_lib = NULL;

static int nvx_mul_overflow(size_t a, size_t b, size_t *out) {
    if (a != 0u && b > SIZE_MAX / a) return 1;
    *out = a * b;
    return 0;
}

static void nvx_set_err(char *err, int errlen, const char *fmt, ...) {
    if (!err || errlen <= 0) return;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(err, (size_t)errlen, fmt, ap);
    va_end(ap);
}

static int nvst(NVENCSTATUS s, const char *what, char *err, int errlen) {
    if (s == NV_ENC_SUCCESS) return 0;
    nvx_set_err(err, errlen, "NVENC %s status=%d", what, (int)s);
    return -1;
}

static const char *nvx_dlerror_str(void) {
    const char *e = dlerror();
    return e ? e : "unknown";
}

static int nvx_load_libs(void **out_cuda, void **out_enc, char *err, int errlen) {
    pthread_mutex_lock(&g_nvx_lock);
    if (!g_cuda_lib) {
        g_cuda_lib = dlopen("libcuda.so.1", RTLD_NOW);
        if (!g_cuda_lib) g_cuda_lib = dlopen("libcuda.so", RTLD_NOW);
        if (!g_cuda_lib) {
            nvx_set_err(err, errlen, "libcuda unavailable: %s", nvx_dlerror_str());
            pthread_mutex_unlock(&g_nvx_lock);
            return -1;
        }
    }
    if (!g_enc_lib) {
        g_enc_lib = dlopen("libnvidia-encode.so", RTLD_NOW);
        if (!g_enc_lib) g_enc_lib = dlopen("libnvidia-encode.so.1", RTLD_NOW);
        if (!g_enc_lib) {
            nvx_set_err(err, errlen, "libnvidia-encode unavailable: %s", nvx_dlerror_str());
            pthread_mutex_unlock(&g_nvx_lock);
            return -1;
        }
    }
    *out_cuda = g_cuda_lib;
    *out_enc = g_enc_lib;
    pthread_mutex_unlock(&g_nvx_lock);
    return 0;
}

static int nvx_bind_cuda_syms(struct NvxEnc *e, void *cuda_lib, char *err, int errlen) {
    e->alloc_pitch = (cuMemAllocPitch_t)dlsym(cuda_lib, "cuMemAllocPitch_v2");
    e->mem_free = (cuMemFree_t)dlsym(cuda_lib, "cuMemFree_v2");
    e->htod = (cuMemcpyHtoD_t)dlsym(cuda_lib, "cuMemcpyHtoD_v2");
    e->ctx_destroy = (cuCtxDestroy_t)dlsym(cuda_lib, "cuCtxDestroy_v2");
    e->pctx_release = (cuDevicePrimaryCtxRelease_t)dlsym(cuda_lib, "cuDevicePrimaryCtxRelease_v2");
    if (!e->alloc_pitch || !e->mem_free || !e->htod) {
        nvx_set_err(err, errlen, "CUDA memory symbols missing");
        return -1;
    }
    return 0;
}

static int nvx_make_context(struct NvxEnc *e, void *cuda_lib, char *err, int errlen) {
    cuInit_t init = (cuInit_t)dlsym(cuda_lib, "cuInit");
    cuDeviceGet_t dget = (cuDeviceGet_t)dlsym(cuda_lib, "cuDeviceGet");
    cuDevicePrimaryCtxRetain_t retain =
        (cuDevicePrimaryCtxRetain_t)dlsym(cuda_lib, "cuDevicePrimaryCtxRetain");
    cuCtxSetCurrent_t setcur = (cuCtxSetCurrent_t)dlsym(cuda_lib, "cuCtxSetCurrent");
    cuCtxGetCurrent_t getcur = (cuCtxGetCurrent_t)dlsym(cuda_lib, "cuCtxGetCurrent");
    if (!init || !dget || !retain || !setcur || !getcur) {
        nvx_set_err(err, errlen, "CUDA context symbols missing");
        return -1;
    }
    if (init(0) != CUDA_SUCCESS) {
        nvx_set_err(err, errlen, "cuInit failed");
        return -1;
    }
    if (dget(&e->dev, 0) != CUDA_SUCCESS) {
        nvx_set_err(err, errlen, "cuDeviceGet failed");
        return -1;
    }
    CUcontext ctx = NULL;
    if (retain(&ctx, e->dev) == CUDA_SUCCESS && ctx) {
        e->cu_ctx = ctx;
        e->owns_pctx = 1;
    } else {
        cuCtxCreate2_t mk = (cuCtxCreate2_t)dlsym(cuda_lib, "cuCtxCreate_v2");
        if (!mk || mk(&ctx, 0, e->dev) != CUDA_SUCCESS || !ctx) {
            nvx_set_err(err, errlen, "CUDA context create failed");
            return -1;
        }
        e->cu_ctx = ctx;
        e->owns_ctx = 1;
    }
    if (setcur(ctx) != CUDA_SUCCESS) {
        nvx_set_err(err, errlen, "cuCtxSetCurrent failed");
        return -1;
    }
    CUcontext active = NULL;
    if (getcur(&active) != CUDA_SUCCESS || !active) {
        nvx_set_err(err, errlen, "no active CUDA context");
        return -1;
    }
    e->cu_ctx = active;
    return 0;
}

static int nvx_validate_fn_list(const NV_ENCODE_API_FUNCTION_LIST *fl) {
    if (!fl) return -1;
    if (!fl->nvEncOpenEncodeSessionEx || !fl->nvEncGetEncodeCaps ||
        !fl->nvEncInitializeEncoder || !fl->nvEncRegisterResource ||
        !fl->nvEncMapInputResource || !fl->nvEncCreateBitstreamBuffer ||
        !fl->nvEncEncodePicture || !fl->nvEncLockBitstream ||
        !fl->nvEncUnlockBitstream || !fl->nvEncDestroyBitstreamBuffer ||
        !fl->nvEncUnmapInputResource || !fl->nvEncUnregisterResource ||
        !fl->nvEncDestroyEncoder) {
        return -1;
    }
    return 0;
}

static int nvx_fill_plane(struct NvxEnc *e, const uint8_t *rgb) {
    if (!e || !e->hbuf || !rgb) return -1;
    if (e->w <= 0 || e->h <= 0 || (e->w & 1) || (e->h & 1)) return -1;
    size_t w = (size_t)e->w;
    size_t h = (size_t)e->h;
    if (e->pitch < w) return -1;
    size_t lh = e->yuv444 ? (h * 3u) : ((h * 3u) / 2u);
    size_t need = 0u;
    if (nvx_mul_overflow(e->pitch, lh, &need) || e->hbuf_sz < need) return -1;

    uint8_t *d = e->hbuf;
    if (e->yuv444) {
        /* Planar YUV444: 3 consecutive planes (G, R-G, B-G), each h rows of pitch bytes. */
        for (size_t y = 0u; y < h; y++) {
            uint8_t *p0 = d + y * e->pitch;
            uint8_t *p1 = d + (h + y) * e->pitch;
            uint8_t *p2 = d + (2u * h + y) * e->pitch;
            for (size_t x = 0u; x < w; x++) {
                const uint8_t *p = rgb + 3u * (y * w + x);
                uint8_t G = p[1];
                p0[x] = G;
                p1[x] = (uint8_t)((unsigned)p[0] - (unsigned)G);
                p2[x] = (uint8_t)((unsigned)p[2] - (unsigned)G);
            }
        }
    } else {
        for (size_t y = 0u; y < h; y++) {
            uint8_t *py = d + y * e->pitch;
            const uint8_t *src = rgb + 3u * (y * w);
            for (size_t x = 0u; x < w; x++) {
                int r = src[3u * x], g = src[3u * x + 1u], b = src[3u * x + 2u];
                py[x] = (uint8_t)((77 * r + 150 * g + 29 * b + 128) >> 8);
            }
        }
        uint8_t *uv = d + h * e->pitch;
        for (size_t y = 0u; y < h / 2u; y++) {
            uint8_t *puv = uv + y * e->pitch;
            for (size_t x = 0u; x < w / 2u; x++) {
                int r = 0, g = 0, b = 0;
                for (size_t dy = 0u; dy < 2u; dy++) {
                    for (size_t dx = 0u; dx < 2u; dx++) {
                        const uint8_t *p = rgb + 3u * ((2u * y + dy) * w + (2u * x + dx));
                        r += p[0]; g += p[1]; b += p[2];
                    }
                }
                r = (r + 2) >> 2; g = (g + 2) >> 2; b = (b + 2) >> 2;
                int u = (-43 * r - 85 * g + 128 * b + 128) >> 8;
                int v = (128 * r - 107 * g - 21 * b + 128) >> 8;
                puv[2u * x] = (uint8_t)(u + 128);
                puv[2u * x + 1u] = (uint8_t)(v + 128);
            }
        }
    }
    return 0;
}

NVX_EXPORT NvxEnc *nvx_create(int w, int h, int fps, int codec, int flags, char *err, int errlen) {
    if (w <= 0 || h <= 0 || w > NVX_MAX_DIM || h > NVX_MAX_DIM) {
        nvx_set_err(err, errlen, "bad size");
        return NULL;
    }
    if ((w & 1) || (h & 1)) {
        nvx_set_err(err, errlen, "width/height must be even");
        return NULL;
    }
    if (codec < 0 || codec > 2) {
        nvx_set_err(err, errlen, "unsupported codec=%d", codec);
        return NULL;
    }
    if (fps < 0) {
        nvx_set_err(err, errlen, "bad fps=%d", fps);
        return NULL;
    }

    void *cuda_lib = NULL, *enc_lib = NULL;
    if (nvx_load_libs(&cuda_lib, &enc_lib, err, errlen) != 0) return NULL;

    struct NvxEnc *e = (struct NvxEnc *)calloc(1, sizeof(*e));
    if (!e) {
        nvx_set_err(err, errlen, "OOM allocating NvxEnc");
        return NULL;
    }
    e->w = w;
    e->h = h;
    e->codec = codec;

    if (nvx_bind_cuda_syms(e, cuda_lib, err, errlen) != 0) {
        nvx_destroy(e);
        return NULL;
    }
    if (nvx_make_context(e, cuda_lib, err, errlen) != 0) {
        nvx_destroy(e);
        return NULL;
    }

    NV_ENCODE_API_FUNCTION_LIST *fl = (NV_ENCODE_API_FUNCTION_LIST *)calloc(1, sizeof(*fl));
    if (!fl) {
        nvx_set_err(err, errlen, "OOM allocating NVENC fn list");
        nvx_destroy(e);
        return NULL;
    }
    fl->version = NV_ENCODE_API_FUNCTION_LIST_VER;
    e->nv = fl;

    typedef NVENCSTATUS (NVENCAPI *create_fn)(NV_ENCODE_API_FUNCTION_LIST *);
    create_fn create = (create_fn)dlsym(enc_lib, "NvEncodeAPICreateInstance");
    if (!create || nvst(create(fl), "CreateInstance", err, errlen) != 0) {
        if (!create) nvx_set_err(err, errlen, "NvEncodeAPICreateInstance missing");
        nvx_destroy(e);
        return NULL;
    }
    if (nvx_validate_fn_list(fl) != 0) {
        nvx_set_err(err, errlen, "NVENC function table incomplete");
        nvx_destroy(e);
        return NULL;
    }

    NV_ENC_OPEN_ENCODE_SESSION_EX_PARAMS op;
    memset(&op, 0, sizeof(op));
    op.version = NV_ENC_OPEN_ENCODE_SESSION_EX_PARAMS_VER;
    op.deviceType = NV_ENC_DEVICE_TYPE_CUDA;
    op.device = e->cu_ctx;
    op.apiVersion = NVENCAPI_VERSION;
    void *enc = NULL;
    if (nvst(fl->nvEncOpenEncodeSessionEx(&op, &enc), "OpenSessionEx", err, errlen) != 0 || !enc) {
        if (!enc && err && errlen > 0 && err[0] == '\0') {
            nvx_set_err(err, errlen, "OpenSessionEx returned NULL session");
        }
        nvx_destroy(e);
        return NULL;
    }
    e->enc = enc;

    const GUID codecGUID = (codec == 1) ? NV_ENC_CODEC_HEVC_GUID :
                           (codec == 2) ? NV_ENC_CODEC_AV1_GUID :
                                          NV_ENC_CODEC_H264_GUID;

    /* Query caps: lossless + YUV444 for H.264 */
    NV_ENC_CAPS_PARAM cp;
    memset(&cp, 0, sizeof(cp));
    cp.version = NV_ENC_CAPS_PARAM_VER;
    int v_lossless = 0, v_yuv444 = 0;
    if (codec == 0) {
        cp.capsToQuery = NV_ENC_CAPS_SUPPORT_LOSSLESS_ENCODE;
        if (fl->nvEncGetEncodeCaps(enc, codecGUID, &cp, &v_lossless) != NV_ENC_SUCCESS) v_lossless = 0;
        cp.capsToQuery = NV_ENC_CAPS_SUPPORT_YUV444_ENCODE;
        if (fl->nvEncGetEncodeCaps(enc, codecGUID, &cp, &v_yuv444) != NV_ENC_SUCCESS) v_yuv444 = 0;
    }
    int use_lossless = (flags & 1) && v_lossless && v_yuv444;
    e->yuv444 = use_lossless;

    NV_ENC_INITIALIZE_PARAMS ip;
    memset(&ip, 0, sizeof(ip));
    ip.version = NV_ENC_INITIALIZE_PARAMS_VER;
    ip.encodeGUID = codecGUID;
    ip.presetGUID = NV_ENC_PRESET_P4_GUID;
    ip.encodeWidth = (uint32_t)w;
    ip.encodeHeight = (uint32_t)h;
    ip.frameRateNum = (fps > 0) ? (uint32_t)fps : 30u;
    ip.frameRateDen = 1u;
    ip.enablePTD = 1u;
    ip.tuningInfo = use_lossless ? NV_ENC_TUNING_INFO_LOSSLESS : NV_ENC_TUNING_INFO_HIGH_QUALITY;

    NV_ENC_PRESET_CONFIG pc;
    memset(&pc, 0, sizeof(pc));
    pc.version = NV_ENC_PRESET_CONFIG_VER;
    pc.presetCfg.version = NV_ENC_CONFIG_VER;
    int preset_ok = 0;
    if (fl->nvEncGetEncodePresetConfigEx) {
        if (fl->nvEncGetEncodePresetConfigEx(enc, codecGUID, ip.presetGUID, ip.tuningInfo, &pc) == NV_ENC_SUCCESS) {
            preset_ok = 1;
        }
    }
    if (!preset_ok && fl->nvEncGetEncodePresetConfig) {
        if (fl->nvEncGetEncodePresetConfig(enc, codecGUID, ip.presetGUID, &pc) == NV_ENC_SUCCESS) {
            preset_ok = 1;
        }
    }
    if (!preset_ok) {
        nvx_set_err(err, errlen, "NVENC preset config query failed");
        nvx_destroy(e);
        return NULL;
    }

    NV_ENC_CONFIG cfg = pc.presetCfg;
    cfg.version = NV_ENC_CONFIG_VER;
    cfg.gopLength = 0xffffffffu;
    cfg.frameIntervalP = 1;
    if (codec == 0) {
        cfg.encodeCodecConfig.h264Config.idrPeriod = 0xffffffffu;
    }
    if (use_lossless) {
        if (codec == 0) cfg.profileGUID = NV_ENC_H264_PROFILE_HIGH_444_GUID;
        cfg.rcParams.rateControlMode = NV_ENC_PARAMS_RC_CONSTQP;
        cfg.rcParams.constQP.qpInterP = 0;
        cfg.rcParams.constQP.qpInterB = 0;
        cfg.rcParams.constQP.qpIntra = 0;
        if (codec == 0) {
            cfg.encodeCodecConfig.h264Config.qpPrimeYZeroTransformBypassFlag = 1;
            cfg.encodeCodecConfig.h264Config.chromaFormatIDC = 3;
            cfg.encodeCodecConfig.h264Config.separateColourPlaneFlag = 0;
        }
    } else {
        cfg.profileGUID = NV_ENC_CODEC_PROFILE_AUTOSELECT_GUID;
        cfg.rcParams.rateControlMode = NV_ENC_PARAMS_RC_CONSTQP;
        cfg.rcParams.constQP.qpInterP = 18;
        cfg.rcParams.constQP.qpInterB = 18;
        cfg.rcParams.constQP.qpIntra = 18;
    }
    ip.encodeConfig = &cfg;
    if (nvst(fl->nvEncInitializeEncoder(enc, &ip), "InitializeEncoder", err, errlen) != 0) {
        nvx_destroy(e);
        return NULL;
    }

    /* CUDA Driver API requires ElementSizeBytes in {4, 8, 16}; 1 returns CUDA_ERROR_INVALID_VALUE. */
    size_t lh = e->yuv444 ? ((size_t)h * 3u) : (((size_t)h * 3u) / 2u);
    if (e->alloc_pitch(&e->dptr, &e->pitch, (size_t)w, lh, 4u) != CUDA_SUCCESS || e->dptr == 0u) {
        nvx_set_err(err, errlen, "cuMemAllocPitch failed");
        nvx_destroy(e);
        return NULL;
    }
    if (e->pitch < (size_t)w || e->pitch > UINT32_MAX ||
        nvx_mul_overflow(e->pitch, lh, &e->hbuf_sz) || e->hbuf_sz == 0u) {
        nvx_set_err(err, errlen, "invalid pitched buffer geometry");
        nvx_destroy(e);
        return NULL;
    }
    e->hbuf = (uint8_t *)calloc(1, e->hbuf_sz);
    if (!e->hbuf) {
        nvx_set_err(err, errlen, "OOM allocating host staging buffer");
        nvx_destroy(e);
        return NULL;
    }

    NV_ENC_REGISTER_RESOURCE rr;
    memset(&rr, 0, sizeof(rr));
    rr.version = NV_ENC_REGISTER_RESOURCE_VER;
    rr.resourceType = NV_ENC_INPUT_RESOURCE_TYPE_CUDADEVICEPTR;
    rr.width = (uint32_t)w;
    rr.height = (uint32_t)h;
    rr.pitch = (uint32_t)e->pitch;
    rr.resourceToRegister = (void *)(uintptr_t)e->dptr;
    rr.bufferFormat = e->yuv444 ? NV_ENC_BUFFER_FORMAT_YUV444 : NV_ENC_BUFFER_FORMAT_NV12;
    rr.bufferUsage = NV_ENC_INPUT_IMAGE;
    if (nvst(fl->nvEncRegisterResource(enc, &rr), "RegisterResource", err, errlen) != 0) {
        nvx_destroy(e);
        return NULL;
    }
    e->reg = rr.registeredResource;

    NV_ENC_MAP_INPUT_RESOURCE mr;
    memset(&mr, 0, sizeof(mr));
    mr.version = NV_ENC_MAP_INPUT_RESOURCE_VER;
    mr.registeredResource = e->reg;
    if (nvst(fl->nvEncMapInputResource(enc, &mr), "MapInputResource", err, errlen) != 0) {
        nvx_destroy(e);
        return NULL;
    }
    e->mapped = mr.mappedResource;

    NV_ENC_CREATE_BITSTREAM_BUFFER bs;
    memset(&bs, 0, sizeof(bs));
    bs.version = NV_ENC_CREATE_BITSTREAM_BUFFER_VER;
    if (nvst(fl->nvEncCreateBitstreamBuffer(enc, &bs), "CreateBitstreamBuffer", err, errlen) != 0) {
        nvx_destroy(e);
        return NULL;
    }
    e->bs = bs.bitstreamBuffer;
    e->frame_idx = 0u;
    return e;
}

NVX_EXPORT int nvx_encode_rgb(NvxEnc *e, const uint8_t *rgb, uint8_t **out, size_t *len, int force_idr) {
    if (!e || !rgb || !out || !len) return -1;
    *out = NULL;
    *len = 0u;
    NV_ENCODE_API_FUNCTION_LIST *fl = (NV_ENCODE_API_FUNCTION_LIST *)e->nv;
    if (!fl || !e->enc || !e->mapped || !e->bs || !e->htod || !e->dptr || !e->hbuf) return -1;
    if (nvx_fill_plane(e, rgb) != 0) return -1;
    if (e->htod(e->dptr, e->hbuf, e->hbuf_sz) != CUDA_SUCCESS) return -2;

    NV_ENC_PIC_PARAMS pp;
    memset(&pp, 0, sizeof(pp));
    pp.version = NV_ENC_PIC_PARAMS_VER;
    pp.inputWidth = (uint32_t)e->w;
    pp.inputHeight = (uint32_t)e->h;
    pp.inputPitch = (uint32_t)e->pitch;
    pp.inputBuffer = e->mapped;
    pp.outputBitstream = e->bs;
    pp.bufferFmt = e->yuv444 ? NV_ENC_BUFFER_FORMAT_YUV444 : NV_ENC_BUFFER_FORMAT_NV12;
    pp.pictureStruct = NV_ENC_PIC_STRUCT_FRAME;
    pp.frameIdx = e->frame_idx;
    pp.encodePicFlags = force_idr ? (NV_ENC_PIC_FLAG_FORCEIDR | NV_ENC_PIC_FLAG_OUTPUT_SPSPPS) : 0u;
    if (e->frame_idx == 0u) pp.encodePicFlags |= NV_ENC_PIC_FLAG_FORCEIDR | NV_ENC_PIC_FLAG_OUTPUT_SPSPPS;

    NVENCSTATUS ns = fl->nvEncEncodePicture(e->enc, &pp);
    if (ns != NV_ENC_SUCCESS) return -3;

    NV_ENC_LOCK_BITSTREAM lb;
    memset(&lb, 0, sizeof(lb));
    lb.version = NV_ENC_LOCK_BITSTREAM_VER;
    lb.outputBitstream = e->bs;
    ns = fl->nvEncLockBitstream(e->enc, &lb);
    if (ns != NV_ENC_SUCCESS) return -4;

    size_t sz = lb.bitstreamSizeInBytes;
    if (sz > 0u) {
        if (!lb.bitstreamBufferPtr) {
            fl->nvEncUnlockBitstream(e->enc, e->bs);
            return -6;
        }
        uint8_t *buf = (uint8_t *)malloc(sz);
        if (!buf) {
            fl->nvEncUnlockBitstream(e->enc, e->bs);
            return -5;
        }
        memcpy(buf, lb.bitstreamBufferPtr, sz);
        *out = buf;
        *len = sz;
    }
    fl->nvEncUnlockBitstream(e->enc, e->bs);
    e->frame_idx++;
    return 0;
}

NVX_EXPORT void nvx_destroy(NvxEnc *e) {
    if (!e) return;
    NV_ENCODE_API_FUNCTION_LIST *fl = (NV_ENCODE_API_FUNCTION_LIST *)e->nv;
    if (fl && e->enc) {
        if (e->bs && fl->nvEncDestroyBitstreamBuffer) {
            fl->nvEncDestroyBitstreamBuffer(e->enc, e->bs);
        }
        if (e->mapped && fl->nvEncUnmapInputResource) {
            fl->nvEncUnmapInputResource(e->enc, e->mapped);
        }
        if (e->reg && fl->nvEncUnregisterResource) {
            fl->nvEncUnregisterResource(e->enc, e->reg);
        }
        if (fl->nvEncDestroyEncoder) {
            fl->nvEncDestroyEncoder(e->enc);
        }
    }
    if (e->dptr && e->mem_free) e->mem_free(e->dptr);
    if (e->owns_ctx && e->cu_ctx && e->ctx_destroy) e->ctx_destroy(e->cu_ctx);
    if (e->owns_pctx && e->pctx_release) e->pctx_release(e->dev);
    free(e->hbuf);
    free(e->nv);
    free(e);
}

NVX_EXPORT int nvx_width(NvxEnc *e) { return e ? e->w : 0; }
NVX_EXPORT int nvx_height(NvxEnc *e) { return e ? e->h : 0; }
NVX_EXPORT int nvx_codec(NvxEnc *e) { return e ? e->codec : -1; }
