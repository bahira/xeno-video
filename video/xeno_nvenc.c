/*
 * XENO-VID + NVENC — H.264 hardware encode via libnvidia-encode.so (NvEncodeAPI).
 *
 * Build (aarch64 GB10, CUDA 13.0, NVENC SDK 12 header vendored as
 * ffnvcodec_nvEncodeAPI.h):
 *   gcc -O2 -fPIC -shared -Wall -Wextra -Werror xeno_nvenc.c \
 *       -o libxeno_nvenc.so -I/usr/local/cuda/include -ldl -lcuda
 *
 * The header is FFmpeg/nv-codec-headers n12.0.16.0 (NVENCAPI 12.0). The GB10
 * driver 580.178.04 reports NVENC API 12.0 and returns
 * NV_ENC_ERR_INVALID_VERSION (15) when given the SDK 13.1 apiVersion, so the
 * SDK 12 header must be used here.
 *
 * Honest limits:
 *   - RGB->NV12 (4:2:0) is a lossy conversion (standard BT.709-ish luma/chroma).
 *   - XORCHROMA / lossless: H.264 High 4:4:4 Predictive with
 *     qpPrimeYZeroTransformBypassFlag=1 and QP=0 is "lossless" per NVENC
 *     (rgb is sent as planar G=Y? no: we send planar 4:4:4 planes built from
 *     G, R-G, B-G so the bypass flag can reconstruct bit-exact RGB). It still
 *     requires NVENC caps SUPPORT_LOSSLESS_ENCODE + YUV444; we fall back to
 *     NV12 if caps are missing.
 */
#include "xeno_nvenc.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dlfcn.h>
#include <cuda.h>
#include "ffnvcodec_nvEncodeAPI.h"

#ifdef _WIN32
#define NVX_EXPORT __declspec(dllexport)
#else
#define NVX_EXPORT __attribute__((visibility("default")))
#endif

typedef int (*cuInit_t)(unsigned);
typedef int (*cuDeviceGet_t)(CUdevice*, int);
typedef int (*cuCtxCreate_t)(CUcontext*, CUctxCreateParams*, unsigned, CUdevice);
typedef int (*cuCtxCreate2_t)(CUcontext*, unsigned, CUdevice);
typedef int (*cuMemAllocPitch_t)(uint64_t*, size_t*, size_t, size_t, unsigned);
typedef int (*cuMemFree_t)(uint64_t);
typedef int (*cuMemcpyHtoD_t)(uint64_t, const void*, size_t);
typedef int (*cuCtxDestroy_t)(CUcontext);
typedef int (*cuDevicePrimaryCtxRetain_t)(CUcontext*, CUdevice);
typedef int (*cuDevicePrimaryCtxRelease_t)(CUdevice);

static cuMemAllocPitch_t g_alloc_pitch;
static cuMemFree_t g_mem_free;
static cuMemcpyHtoD_t g_htod;
static cuCtxDestroy_t g_ctx_destroy;
static cuDevicePrimaryCtxRelease_t g_pctx_release;
static CUdevice g_dev = 0;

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
    int frame_idx;
    uint8_t *hbuf;
    size_t hbuf_sz;
};

static int nvst(NVENCSTATUS s, const char *what, char *err, int errlen){
    if(s == NV_ENC_SUCCESS) return 0;
    if(err && errlen > 0) snprintf(err, errlen, "NVENC %s status=%d", what, (int)s);
    return -1;
}

static void *g_enc_lib; static void *g_cuda_lib;

static int nvx_load_libs(char *err, int errlen){
    if(g_enc_lib && g_cuda_lib) return 0;
    g_cuda_lib = dlopen("libcuda.so.1", RTLD_NOW);
    if(!g_cuda_lib) g_cuda_lib = dlopen("libcuda.so", RTLD_NOW);
    if(!g_cuda_lib){ if(err) snprintf(err, errlen, "libcuda unavailable: %s", dlerror()); return -1; }
    g_enc_lib = dlopen("libnvidia-encode.so", RTLD_NOW);
    if(!g_enc_lib) g_enc_lib = dlopen("libnvidia-encode.so.1", RTLD_NOW);
    if(!g_enc_lib){ if(err) snprintf(err, errlen, "libnvidia-encode unavailable: %s", dlerror()); return -1; }
    g_alloc_pitch = (cuMemAllocPitch_t)dlsym(g_cuda_lib, "cuMemAllocPitch_v2");
    g_mem_free = (cuMemFree_t)dlsym(g_cuda_lib, "cuMemFree_v2");
    g_htod = (cuMemcpyHtoD_t)dlsym(g_cuda_lib, "cuMemcpyHtoD_v2");
    g_ctx_destroy = (cuCtxDestroy_t)dlsym(g_cuda_lib, "cuCtxDestroy_v2");
    g_pctx_release = (cuDevicePrimaryCtxRelease_t)dlsym(g_cuda_lib, "cuDevicePrimaryCtxRelease_v2");
    return 0;
}

static int nvx_make_context(char *err, int errlen){
    cuInit_t init = (cuInit_t)dlsym(g_cuda_lib, "cuInit");
    cuDeviceGet_t dget = (cuDeviceGet_t)dlsym(g_cuda_lib, "cuDeviceGet");
    cuDevicePrimaryCtxRetain_t retain = (cuDevicePrimaryCtxRetain_t)dlsym(g_cuda_lib, "cuDevicePrimaryCtxRetain");
    if(!init || !dget || !retain){ if(err) snprintf(err, errlen, "CUDA symbols missing"); return -1; }
    init(0);
    if(dget(&g_dev, 0) != 0){ if(err) snprintf(err, errlen, "cuDeviceGet failed"); return -1; }
    CUcontext ctx = NULL;
    if(retain(&ctx, g_dev) != 0){
        cuCtxCreate2_t mk = (cuCtxCreate2_t)dlsym(g_cuda_lib, "cuCtxCreate_v2");
        if(!mk || mk(&ctx, 0, g_dev) != 0){ if(err) snprintf(err, errlen, "CUDA context create failed"); return -1; }
    }
    /* bind it as current so cuMemAllocPitch / cuMemcpyHtoD see an active ctx */
    typedef CUresult (*cuCtxSetCurrent_t)(CUcontext);
    cuCtxSetCurrent_t setcur = (cuCtxSetCurrent_t)dlsym(g_cuda_lib, "cuCtxSetCurrent");
    if(setcur) setcur(ctx);
    return 0;
}

static int nvx_fill_plane(struct NvxEnc *e, const uint8_t *rgb){
    int w = e->w, h = e->h;
    uint8_t *d = e->hbuf;
    if(e->yuv444){
        /* plane G, (R-G), (B-G) as 3 planes at pitch 2*w? use YUV444 with pitch=w,
         * planes at rows*h* w and 2*rows*w for 4:4:4 = 3 full planes, but NVENC
         * YUV444 input pitch for CUDA is per-plane? For NV12: Y plane (h rows),
         * UV interleaved. For YUV444 (IYUV): NVENC expects 3 planes packed
         * sequentially: each plane pitch = w (aligned to 4? use pitch). */
        for(int y=0;y<h;y++){
            uint8_t *p0 = d + (size_t)y*e->pitch;
            uint8_t *p1 = d + (size_t)(h + y)*e->pitch;
            uint8_t *p2 = d + (size_t)(2*h + y)*e->pitch;
            for(int x=0;x<w;x++){
                const uint8_t *p = rgb + 3*((size_t)y*w + x);
                uint8_t G=p[1];
                p0[x] = G;
                p1[x] = (uint8_t)(p[0]-G);
                p2[x] = (uint8_t)(p[2]-G);
            }
        }
    } else {
        for(int y=0;y<h;y++){
            uint8_t *py = d + (size_t)y*e->pitch;
            const uint8_t *src = rgb + 3*((size_t)y*w);
            for(int x=0;x<w;x++){
                int r=src[3*x], g=src[3*x+1], b=src[3*x+2];
                py[x] = (uint8_t)((77*r + 150*g + 29*b + 128) >> 8);
            }
        }
        uint8_t *uv = d + (size_t)h*e->pitch;
        for(int y=0;y<h/2;y++){
            uint8_t *puv = uv + (size_t)y*e->pitch;
            for(int x=0;x<w/2;x++){
                int r=0,g=0,b=0;
                for(int dy=0;dy<2;dy++) for(int dx=0;dx<2;dx++){
                    const uint8_t *p = rgb + 3*((size_t)(2*y+dy)*w + (2*x+dx));
                    r+=p[0]; g+=p[1]; b+=p[2];
                }
                r=(r+2)>>2; g=(g+2)>>2; b=(b+2)>>2;
                int u = (-43*r - 85*g + 128*b + 128) >> 8;
                int v = (128*r - 107*g - 21*b + 128) >> 8;
                puv[2*x] = (uint8_t)(u + 128);
                puv[2*x+1] = (uint8_t)(v + 128);
            }
        }
    }
    return 0;
}

NVX_EXPORT NvxEnc *nvx_create(int w, int h, int fps, int codec, int flags, char *err, int errlen){
    if(w<=0||h<=0){ if(err) snprintf(err,errlen,"bad size"); return NULL; }
    if((w&1)||(h&1)){ if(err) snprintf(err,errlen,"width/height must be even"); return NULL; }
    if(nvx_load_libs(err,errlen)) return NULL;
    if(nvx_make_context(err,errlen)) return NULL;

    NV_ENCODE_API_FUNCTION_LIST *fl = calloc(1, sizeof(*fl));
    fl->version = NV_ENCODE_API_FUNCTION_LIST_VER;
    typedef NVENCSTATUS (NVENCAPI* create_fn)(NV_ENCODE_API_FUNCTION_LIST*);
    create_fn create = (create_fn)dlsym(g_enc_lib, "NvEncodeAPICreateInstance");
    if(!create || nvst(create(fl), "CreateInstance", err, errlen)){ free(fl); return NULL; }

    NV_ENC_OPEN_ENCODE_SESSION_EX_PARAMS op; memset(&op,0,sizeof(op));
    op.version = NV_ENC_OPEN_ENCODE_SESSION_EX_PARAMS_VER;
    op.deviceType = NV_ENC_DEVICE_TYPE_CUDA;
    CUcontext ctx = NULL;
    typedef CUresult (*cuCtxGetCurrent_t)(CUcontext*);
    ((cuCtxGetCurrent_t)dlsym(g_cuda_lib,"cuCtxGetCurrent"))(&ctx);
    if(!ctx){
        /* nvx_make_context retained the primary ctx; fetch it again */
        cuDevicePrimaryCtxRetain_t retain = (cuDevicePrimaryCtxRetain_t)dlsym(g_cuda_lib, "cuDevicePrimaryCtxRetain");
        if(!retain || retain(&ctx, g_dev) != 0){ if(err) snprintf(err,errlen,"no CUDA context"); free(fl); return NULL; }
    }
    op.device = ctx;
    op.apiVersion = NVENCAPI_VERSION;
    void *enc = NULL;
    if(nvst(fl->nvEncOpenEncodeSessionEx(&op, &enc), "OpenSessionEx", err, errlen)){
        free(fl); return NULL;
    }
    struct NvxEnc *e = calloc(1, sizeof(*e));
    e->nv = fl; e->enc = enc; e->w = w; e->h = h; e->codec = codec;

    const GUID codecGUID = (codec == 1) ? NV_ENC_CODEC_HEVC_GUID :
                           (codec == 2) ? NV_ENC_CODEC_AV1_GUID :
                                          NV_ENC_CODEC_H264_GUID;

    /* Query caps: lossless + YUV444 for codec */
    NV_ENC_CAPS_PARAM cp; memset(&cp,0,sizeof(cp)); cp.version=NV_ENC_CAPS_PARAM_VER;
    int v_lossless=0, v_yuv444=0;
    if(codec == 0){
        cp.capsToQuery = NV_ENC_CAPS_SUPPORT_LOSSLESS_ENCODE;
        fl->nvEncGetEncodeCaps(enc, codecGUID, &cp, &v_lossless);
        cp.capsToQuery = NV_ENC_CAPS_SUPPORT_YUV444_ENCODE;
        fl->nvEncGetEncodeCaps(enc, codecGUID, &cp, &v_yuv444);
    }
    int use_lossless = (flags & 1) && v_lossless && v_yuv444;
    e->yuv444 = use_lossless;

    NV_ENC_INITIALIZE_PARAMS ip; memset(&ip,0,sizeof(ip));
    ip.version = NV_ENC_INITIALIZE_PARAMS_VER;
    ip.encodeGUID = codecGUID;
    ip.presetGUID = (codec == 0 && use_lossless) ? NV_ENC_PRESET_P4_GUID : NV_ENC_PRESET_P4_GUID;
    ip.encodeWidth = w; ip.encodeHeight = h;
    ip.frameRateNum = fps > 0 ? fps : 30; ip.frameRateDen = 1;
    ip.enablePTD = 1;
    ip.tuningInfo = use_lossless ? NV_ENC_TUNING_INFO_LOSSLESS : NV_ENC_TUNING_INFO_HIGH_QUALITY;

    NV_ENC_PRESET_CONFIG pc; memset(&pc,0,sizeof(pc));
    pc.version = NV_ENC_PRESET_CONFIG_VER; pc.presetCfg.version = NV_ENC_CONFIG_VER;
    if(fl->nvEncGetEncodePresetConfigEx){
        if(nvst(fl->nvEncGetEncodePresetConfigEx(enc, codecGUID, ip.presetGUID, ip.tuningInfo, &pc), "PresetConfigEx", err, errlen)){
            /* fallback to default preset query */
        }
    }
    NV_ENC_CONFIG cfg = pc.presetCfg; cfg.version = NV_ENC_CONFIG_VER;
    cfg.gopLength = 0xffffffffu; cfg.frameIntervalP = 1;
    if(codec == 0){
        cfg.encodeCodecConfig.h264Config.idrPeriod = 0xffffffffu;
    }
    if(use_lossless){
        if(codec == 0) cfg.profileGUID = NV_ENC_H264_PROFILE_HIGH_444_GUID;
        cfg.rcParams.rateControlMode = NV_ENC_PARAMS_RC_CONSTQP;
        cfg.rcParams.constQP.qpInterP = 0; cfg.rcParams.constQP.qpInterB = 0; cfg.rcParams.constQP.qpIntra = 0;
        if(codec == 0){
            cfg.encodeCodecConfig.h264Config.qpPrimeYZeroTransformBypassFlag = 1;
            cfg.encodeCodecConfig.h264Config.chromaFormatIDC = 3;
            cfg.encodeCodecConfig.h264Config.separateColourPlaneFlag = 0;
        }
    } else {
        cfg.profileGUID = NV_ENC_CODEC_PROFILE_AUTOSELECT_GUID;
        cfg.rcParams.rateControlMode = NV_ENC_PARAMS_RC_CONSTQP;
        cfg.rcParams.constQP.qpInterP = 18; cfg.rcParams.constQP.qpInterB = 18; cfg.rcParams.constQP.qpIntra = 18;
    }
    ip.encodeConfig = &cfg;
    if(nvst(fl->nvEncInitializeEncoder(enc, &ip), "InitializeEncoder", err, errlen)){ free(e); return NULL; }

    /* input device buffer */
    size_t lh = e->yuv444 ? (size_t)h*3 : (size_t)h*3/2;
    if(g_alloc_pitch(&e->dptr, &e->pitch, (size_t)w, lh, 4) != 0){
        if(err) snprintf(err,errlen,"cuMemAllocPitch failed");
        free(e); return NULL;
    }
    e->hbuf_sz = (size_t)e->pitch * lh;
    e->hbuf = calloc(1, e->hbuf_sz);
    NV_ENC_REGISTER_RESOURCE rr; memset(&rr,0,sizeof(rr));
    rr.version = NV_ENC_REGISTER_RESOURCE_VER;
    rr.resourceType = NV_ENC_INPUT_RESOURCE_TYPE_CUDADEVICEPTR;
    rr.width = w; rr.height = h; rr.pitch = (uint32_t)e->pitch;
    rr.resourceToRegister = (void*)e->dptr;
    rr.bufferFormat = e->yuv444 ? NV_ENC_BUFFER_FORMAT_YUV444 : NV_ENC_BUFFER_FORMAT_NV12;
    rr.bufferUsage = NV_ENC_INPUT_IMAGE;
    if(nvst(fl->nvEncRegisterResource(enc, &rr), "RegisterResource", err, errlen)){ free(e); return NULL; }
    e->reg = rr.registeredResource;
    NV_ENC_MAP_INPUT_RESOURCE mr; memset(&mr,0,sizeof(mr));
    mr.version = NV_ENC_MAP_INPUT_RESOURCE_VER; mr.registeredResource = e->reg;
    if(nvst(fl->nvEncMapInputResource(enc, &mr), "MapInputResource", err, errlen)){ free(e); return NULL; }
    e->mapped = mr.mappedResource;
    NV_ENC_CREATE_BITSTREAM_BUFFER bs; memset(&bs,0,sizeof(bs));
    bs.version = NV_ENC_CREATE_BITSTREAM_BUFFER_VER;
    if(nvst(fl->nvEncCreateBitstreamBuffer(enc, &bs), "CreateBitstreamBuffer", err, errlen)){ free(e); return NULL; }
    e->bs = bs.bitstreamBuffer;
    e->frame_idx = 0;
    return e;
}

NVX_EXPORT int nvx_encode_rgb(NvxEnc *e, const uint8_t *rgb, uint8_t **out, size_t *len, int force_idr){
    if(!e || !rgb || !out || !len) return -1;
    *out = NULL; *len = 0;
    nvx_fill_plane(e, rgb);
    if(g_htod(e->dptr, e->hbuf, e->hbuf_sz) != 0) return -2;
    NV_ENCODE_API_FUNCTION_LIST *fl = (NV_ENCODE_API_FUNCTION_LIST*)e->nv;
    NV_ENC_PIC_PARAMS pp; memset(&pp,0,sizeof(pp));
    pp.version = NV_ENC_PIC_PARAMS_VER;
    pp.inputWidth = e->w; pp.inputHeight = e->h; pp.inputPitch = (uint32_t)e->pitch;
    pp.inputBuffer = e->mapped; pp.outputBitstream = e->bs;
    pp.bufferFmt = e->yuv444 ? NV_ENC_BUFFER_FORMAT_YUV444 : NV_ENC_BUFFER_FORMAT_NV12;
    pp.pictureStruct = NV_ENC_PIC_STRUCT_FRAME;
    pp.frameIdx = e->frame_idx;
    pp.encodePicFlags = force_idr ? (NV_ENC_PIC_FLAG_FORCEIDR | NV_ENC_PIC_FLAG_OUTPUT_SPSPPS) : 0;
    if(e->frame_idx == 0) pp.encodePicFlags |= NV_ENC_PIC_FLAG_FORCEIDR | NV_ENC_PIC_FLAG_OUTPUT_SPSPPS;
    NVENCSTATUS ns = fl->nvEncEncodePicture(e->enc, &pp);
    if(ns != NV_ENC_SUCCESS) return -3;
    NV_ENC_LOCK_BITSTREAM lb; memset(&lb,0,sizeof(lb));
    lb.version = NV_ENC_LOCK_BITSTREAM_VER; lb.outputBitstream = e->bs;
    ns = fl->nvEncLockBitstream(e->enc, &lb);
    if(ns != NV_ENC_SUCCESS) return -4;
    size_t sz = lb.bitstreamSizeInBytes;
    if(sz > 0){
        uint8_t *buf = malloc(sz);
        if(!buf){ fl->nvEncUnlockBitstream(e->enc, e->bs); return -5; }
        memcpy(buf, lb.bitstreamBufferPtr, sz);
        *out = buf; *len = sz;
    }
    fl->nvEncUnlockBitstream(e->enc, e->bs);
    e->frame_idx++;
    return 0;
}

NVX_EXPORT void nvx_destroy(NvxEnc *e){
    if(!e) return;
    NV_ENCODE_API_FUNCTION_LIST *fl = (NV_ENCODE_API_FUNCTION_LIST*)e->nv;
    if(fl && e->enc){
        if(e->bs) fl->nvEncDestroyBitstreamBuffer(e->enc, e->bs);
        if(e->mapped) fl->nvEncUnmapInputResource(e->enc, e->mapped);
        if(e->reg) fl->nvEncUnregisterResource(e->enc, e->reg);
        fl->nvEncDestroyEncoder(e->enc);
    }
    if(e->dptr && g_mem_free) g_mem_free(e->dptr);
    free(e->hbuf);
    free(e);
}

NVX_EXPORT int nvx_width(NvxEnc *e){ return e ? e->w : 0; }
NVX_EXPORT int nvx_height(NvxEnc *e){ return e ? e->h : 0; }
NVX_EXPORT int nvx_codec(NvxEnc *e){ return e ? e->codec : -1; }
