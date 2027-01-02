/*
 * CPU-only unit test for video/xeno_nvenc.c using linker-wrapped dlopen/dlsym.
 * Verifies every hardened validation, error-cleanup, YUV444/NV12 pitch fill,
 * NULL bitstream pointer, and destroy path under ASan/UBSan with zero GPU.
 * Real GPU NVENC hardware encoding / YUV444 memcmp==0 remains unverified here.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "xeno_nvenc.h"
#include "ffnvcodec_nvEncodeAPI.h"

typedef int CUdevice;
typedef int CUresult;
typedef struct CUctx_st *CUcontext;
#define CUDA_SUCCESS 0

#define CHECK(cond, msg) do {                                                 \
    if (!(cond)) {                                                            \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, msg);         \
        return 1;                                                             \
    }                                                                         \
} while (0)

static int g_fake_cuda_handle = 1;
static int g_fake_enc_handle = 2;
static int g_fake_ctx_handle = 3;
static int g_fake_enc_session = 4;
static int g_fake_reg = 5;
static int g_fake_map = 6;
static int g_fake_bs = 7;

static int g_fail_stage = 0; /* 0 = none */
static int g_cu_init_fail = 0;
static int g_dlopen_fail = 0;
static int g_missing_cuda_sym = 0;
static int g_missing_nvenc_fn = 0;
static int g_cap_lossless = 1;
static int g_cap_yuv444 = 1;
static int g_null_bs_ptr = 0;
static int g_encode_fail = 0;
static int g_preset_ex_fail = 0;
static int g_preset_fb_fail = 0;
static unsigned g_last_elem_size = 0;
static size_t g_last_pitch = 0;
static size_t g_last_htod_sz = 0;
static int g_destroy_enc_cnt = 0;
static int g_destroy_bs_cnt = 0;
static int g_unmap_cnt = 0;
static int g_unreg_cnt = 0;
static int g_mem_free_cnt = 0;
static int g_pctx_release_cnt = 0;
static uint8_t g_fake_packet[8] = {0, 0, 0, 1, 0x67, 0x42, 0x00, 0x1E};
static uint8_t *g_fake_dev_buf = NULL;

static void reset_counters(void) {
    g_fail_stage = 0;
    g_cu_init_fail = 0;
    g_dlopen_fail = 0;
    g_missing_cuda_sym = 0;
    g_missing_nvenc_fn = 0;
    g_cap_lossless = 1;
    g_cap_yuv444 = 1;
    g_null_bs_ptr = 0;
    g_encode_fail = 0;
    g_preset_ex_fail = 0;
    g_preset_fb_fail = 0;
    g_last_elem_size = 0;
    g_last_pitch = 0;
    g_last_htod_sz = 0;
    g_destroy_enc_cnt = 0;
    g_destroy_bs_cnt = 0;
    g_unmap_cnt = 0;
    g_unreg_cnt = 0;
    g_mem_free_cnt = 0;
    g_pctx_release_cnt = 0;
}

static CUresult mock_cuInit(unsigned f) { (void)f; return g_cu_init_fail ? 1 : CUDA_SUCCESS; }
static CUresult mock_cuDeviceGet(CUdevice *d, int ord) { (void)ord; *d = 0; return CUDA_SUCCESS; }
static CUresult mock_cuRetain(CUcontext *c, CUdevice d) { (void)d; *c = (CUcontext)&g_fake_ctx_handle; return CUDA_SUCCESS; }
static CUresult mock_cuRelease(CUdevice d) { (void)d; g_pctx_release_cnt++; return CUDA_SUCCESS; }
static CUresult mock_cuSetCur(CUcontext c) { (void)c; return CUDA_SUCCESS; }
static CUresult mock_cuGetCur(CUcontext *c) { *c = (CUcontext)&g_fake_ctx_handle; return CUDA_SUCCESS; }
static CUresult mock_cuAllocPitch(uint64_t *dptr, size_t *pitch, size_t w, size_t h, unsigned elem) {
    g_last_elem_size = elem;
    if (g_fail_stage == 2) return 2;
    size_t p = (w + 63u) & ~(size_t)63u;
    free(g_fake_dev_buf);
    g_fake_dev_buf = (uint8_t *)calloc(p, h);
    if (!g_fake_dev_buf) return 2;
    *dptr = (uint64_t)(uintptr_t)g_fake_dev_buf;
    *pitch = p;
    g_last_pitch = p;
    return CUDA_SUCCESS;
}
static CUresult mock_cuMemFree(uint64_t dptr) {
    (void)dptr;
    g_mem_free_cnt++;
    free(g_fake_dev_buf);
    g_fake_dev_buf = NULL;
    return CUDA_SUCCESS;
}
static CUresult mock_cuHtoD(uint64_t dst, const void *src, size_t bytes) {
    g_last_htod_sz = bytes;
    if (!dst || !src) return 1;
    memcpy((void *)(uintptr_t)dst, src, bytes);
    return CUDA_SUCCESS;
}

static NVENCSTATUS NVENCAPI mock_open_session(NV_ENC_OPEN_ENCODE_SESSION_EX_PARAMS *p, void **enc) {
    (void)p;
    if (g_fail_stage == 1) return NV_ENC_ERR_GENERIC;
    *enc = &g_fake_enc_session;
    return NV_ENC_SUCCESS;
}
static NVENCSTATUS NVENCAPI mock_get_caps(void *enc, GUID g, NV_ENC_CAPS_PARAM *cp, int *val) {
    (void)enc; (void)g;
    if (cp->capsToQuery == NV_ENC_CAPS_SUPPORT_LOSSLESS_ENCODE) *val = g_cap_lossless;
    else if (cp->capsToQuery == NV_ENC_CAPS_SUPPORT_YUV444_ENCODE) *val = g_cap_yuv444;
    else *val = 0;
    return NV_ENC_SUCCESS;
}
static NVENCSTATUS NVENCAPI mock_preset_ex(void *enc, GUID g, GUID p, NV_ENC_TUNING_INFO t, NV_ENC_PRESET_CONFIG *pc) {
    (void)enc; (void)g; (void)p; (void)t; (void)pc;
    return g_preset_ex_fail ? NV_ENC_ERR_GENERIC : NV_ENC_SUCCESS;
}
static NVENCSTATUS NVENCAPI mock_preset_fb(void *enc, GUID g, GUID p, NV_ENC_PRESET_CONFIG *pc) {
    (void)enc; (void)g; (void)p; (void)pc;
    return g_preset_fb_fail ? NV_ENC_ERR_GENERIC : NV_ENC_SUCCESS;
}
static NVENCSTATUS NVENCAPI mock_init(void *enc, NV_ENC_INITIALIZE_PARAMS *ip) {
    (void)enc; (void)ip;
    return (g_fail_stage == 3) ? NV_ENC_ERR_INVALID_PARAM : NV_ENC_SUCCESS;
}
static NVENCSTATUS NVENCAPI mock_reg(void *enc, NV_ENC_REGISTER_RESOURCE *rr) {
    (void)enc;
    if (g_fail_stage == 4) return NV_ENC_ERR_GENERIC;
    rr->registeredResource = &g_fake_reg;
    return NV_ENC_SUCCESS;
}
static NVENCSTATUS NVENCAPI mock_map(void *enc, NV_ENC_MAP_INPUT_RESOURCE *mr) {
    (void)enc;
    if (g_fail_stage == 5) return NV_ENC_ERR_GENERIC;
    mr->mappedResource = &g_fake_map;
    return NV_ENC_SUCCESS;
}
static NVENCSTATUS NVENCAPI mock_create_bs(void *enc, NV_ENC_CREATE_BITSTREAM_BUFFER *bs) {
    (void)enc;
    if (g_fail_stage == 6) return NV_ENC_ERR_OUT_OF_MEMORY;
    bs->bitstreamBuffer = &g_fake_bs;
    return NV_ENC_SUCCESS;
}
static NVENCSTATUS NVENCAPI mock_encode(void *enc, NV_ENC_PIC_PARAMS *pp) {
    (void)enc; (void)pp;
    return g_encode_fail ? NV_ENC_ERR_GENERIC : NV_ENC_SUCCESS;
}
static NVENCSTATUS NVENCAPI mock_lock_bs(void *enc, NV_ENC_LOCK_BITSTREAM *lb) {
    (void)enc;
    lb->bitstreamSizeInBytes = sizeof(g_fake_packet);
    lb->bitstreamBufferPtr = g_null_bs_ptr ? NULL : g_fake_packet;
    return NV_ENC_SUCCESS;
}
static NVENCSTATUS NVENCAPI mock_unlock_bs(void *enc, NV_ENC_OUTPUT_PTR bs) {
    (void)enc; (void)bs;
    return NV_ENC_SUCCESS;
}
static NVENCSTATUS NVENCAPI mock_destroy_bs(void *enc, NV_ENC_OUTPUT_PTR bs) {
    (void)enc; (void)bs;
    g_destroy_bs_cnt++;
    return NV_ENC_SUCCESS;
}
static NVENCSTATUS NVENCAPI mock_unmap(void *enc, NV_ENC_INPUT_PTR m) {
    (void)enc; (void)m;
    g_unmap_cnt++;
    return NV_ENC_SUCCESS;
}
static NVENCSTATUS NVENCAPI mock_unreg(void *enc, NV_ENC_REGISTERED_PTR r) {
    (void)enc; (void)r;
    g_unreg_cnt++;
    return NV_ENC_SUCCESS;
}
static NVENCSTATUS NVENCAPI mock_destroy_enc(void *enc) {
    (void)enc;
    g_destroy_enc_cnt++;
    return NV_ENC_SUCCESS;
}

static NVENCSTATUS NVENCAPI mock_create_instance(NV_ENCODE_API_FUNCTION_LIST *fl) {
    fl->nvEncOpenEncodeSessionEx = mock_open_session;
    fl->nvEncGetEncodeCaps = mock_get_caps;
    fl->nvEncGetEncodePresetConfigEx = mock_preset_ex;
    fl->nvEncGetEncodePresetConfig = mock_preset_fb;
    fl->nvEncInitializeEncoder = mock_init;
    fl->nvEncRegisterResource = mock_reg;
    fl->nvEncMapInputResource = mock_map;
    fl->nvEncCreateBitstreamBuffer = mock_create_bs;
    fl->nvEncEncodePicture = mock_encode;
    fl->nvEncLockBitstream = mock_lock_bs;
    fl->nvEncUnlockBitstream = mock_unlock_bs;
    fl->nvEncDestroyBitstreamBuffer = g_missing_nvenc_fn ? NULL : mock_destroy_bs;
    fl->nvEncUnmapInputResource = mock_unmap;
    fl->nvEncUnregisterResource = mock_unreg;
    fl->nvEncDestroyEncoder = mock_destroy_enc;
    return NV_ENC_SUCCESS;
}

void *__wrap_dlopen(const char *name, int flags) {
    (void)flags;
    if (g_dlopen_fail) return NULL;
    if (name && strstr(name, "cuda")) return &g_fake_cuda_handle;
    if (name && strstr(name, "nvidia-encode")) return &g_fake_enc_handle;
    return NULL;
}

void *__wrap_dlsym(void *handle, const char *sym) {
    if (!sym) return NULL;
    if (handle == &g_fake_cuda_handle) {
        if (g_missing_cuda_sym && strcmp(sym, "cuMemcpyHtoD_v2") == 0) return NULL;
        if (strcmp(sym, "cuInit") == 0) return (void *)(uintptr_t)mock_cuInit;
        if (strcmp(sym, "cuDeviceGet") == 0) return (void *)(uintptr_t)mock_cuDeviceGet;
        if (strcmp(sym, "cuDevicePrimaryCtxRetain") == 0) return (void *)(uintptr_t)mock_cuRetain;
        if (strcmp(sym, "cuDevicePrimaryCtxRelease_v2") == 0) return (void *)(uintptr_t)mock_cuRelease;
        if (strcmp(sym, "cuCtxSetCurrent") == 0) return (void *)(uintptr_t)mock_cuSetCur;
        if (strcmp(sym, "cuCtxGetCurrent") == 0) return (void *)(uintptr_t)mock_cuGetCur;
        if (strcmp(sym, "cuMemAllocPitch_v2") == 0) return (void *)(uintptr_t)mock_cuAllocPitch;
        if (strcmp(sym, "cuMemFree_v2") == 0) return (void *)(uintptr_t)mock_cuMemFree;
        if (strcmp(sym, "cuMemcpyHtoD_v2") == 0) return (void *)(uintptr_t)mock_cuHtoD;
        return NULL;
    }
    if (handle == &g_fake_enc_handle) {
        if (strcmp(sym, "NvEncodeAPICreateInstance") == 0) return (void *)(uintptr_t)mock_create_instance;
        return NULL;
    }
    return NULL;
}

int main(void) {
    char err[128] = {0};

    /* 1. Parameter validation (incl. NULL err, errlen=0, bounds, odd dims, invalid codec/fps). */
    CHECK(nvx_create(0, 480, 30, 0, 0, NULL, 0) == NULL, "reject w=0");
    CHECK(nvx_create(640, 0, 30, 0, 0, err, 0) == NULL, "reject h=0 errlen=0");
    CHECK(nvx_create(16386, 480, 30, 0, 0, err, sizeof(err)) == NULL, "reject w>16384");
    CHECK(nvx_create(641, 480, 30, 0, 0, err, sizeof(err)) == NULL, "reject odd width");
    CHECK(nvx_create(640, 481, 30, 0, 0, err, sizeof(err)) == NULL, "reject odd height");
    CHECK(nvx_create(640, 480, 30, 9, 0, err, sizeof(err)) == NULL, "reject codec=9");
    CHECK(nvx_create(640, 480, -1, 0, 0, err, sizeof(err)) == NULL, "reject fps=-1");
    CHECK(nvx_width(NULL) == 0 && nvx_height(NULL) == 0 && nvx_codec(NULL) == -1, "NULL getters");
    nvx_destroy(NULL);

    /* 2. Loader / symbol / cuInit / preset failure handling. */
    reset_counters(); g_dlopen_fail = 1;
    CHECK(nvx_create(64, 64, 30, 0, 0, err, sizeof(err)) == NULL, "dlopen fail");
    reset_counters(); g_missing_cuda_sym = 1;
    CHECK(nvx_create(64, 64, 30, 0, 0, err, sizeof(err)) == NULL, "missing cuMemcpyHtoD_v2");
    reset_counters(); g_cu_init_fail = 1;
    CHECK(nvx_create(64, 64, 30, 0, 0, err, sizeof(err)) == NULL, "cuInit fail");
    reset_counters(); g_missing_nvenc_fn = 1;
    CHECK(nvx_create(64, 64, 30, 0, 0, err, sizeof(err)) == NULL && g_pctx_release_cnt == 1,
          "incomplete fn list releases ctx");
    reset_counters(); g_preset_ex_fail = 1; g_preset_fb_fail = 1;
    CHECK(nvx_create(64, 64, 30, 0, 0, err, sizeof(err)) == NULL && g_destroy_enc_cnt == 1 &&
          g_pctx_release_cnt == 1, "preset fail destroys encoder & ctx");

    /* 3. Cleanup on every partial-init failure stage 1..6 (0 leaks under ASan/LSan). */
    for (int st = 1; st <= 6; st++) {
        reset_counters();
        g_fail_stage = st;
        CHECK(nvx_create(64, 64, 30, 0, 1, err, sizeof(err)) == NULL, "stage fail returns NULL");
        CHECK(g_pctx_release_cnt == 1, "stage fail releases primary ctx");
        if (st >= 2) CHECK(g_destroy_enc_cnt == 1, "stage>=2 destroys encoder");
        if (st >= 4) CHECK(g_mem_free_cnt == 1, "stage>=4 frees device buf");
        if (st >= 5) CHECK(g_unreg_cnt == 1, "stage>=5 unregisters resource");
        if (st >= 6) CHECK(g_unmap_cnt == 1, "stage>=6 unmaps resource");
    }

    /* 4. YUV444 lossless path (10x6 -> pitch=64, 3*6 = 18 rows) + NULL bs ptr + encode fail. */
    reset_counters();
    NvxEnc *e = nvx_create(10, 6, 30, 0, 1, err, sizeof(err));
    CHECK(e != NULL, "create yuv444 mock");
    CHECK(g_last_elem_size == 4u, "cuMemAllocPitch ElementSizeBytes == 4");
    CHECK(g_last_pitch == 64u, "pitch aligned to 64");
    uint8_t rgb[10 * 6 * 3];
    for (int y = 0; y < 6; y++) {
        for (int x = 0; x < 10; x++) {
            uint8_t *p = rgb + 3 * (y * 10 + x);
            p[0] = (uint8_t)(100 + x);
            p[1] = (uint8_t)(50 + y);
            p[2] = (uint8_t)(20 + x + y);
        }
    }
    uint8_t *out = NULL;
    size_t len = 0;
    CHECK(nvx_encode_rgb(e, rgb, &out, &len, 1) == 0 && out && len == sizeof(g_fake_packet), "encode yuv444");
    CHECK(g_last_htod_sz == 64u * 18u, "yuv444 staging buffer is pitch * 3 * h");
    /* Verify G, R-G, B-G plane packing at (x=3, y=2) */
    uint8_t G = g_fake_dev_buf[2 * 64 + 3];
    uint8_t RG = g_fake_dev_buf[(6 + 2) * 64 + 3];
    uint8_t BG = g_fake_dev_buf[(12 + 2) * 64 + 3];
    CHECK(G == 52 && RG == 51 && BG == (uint8_t)(25 - 52), "yuv444 G/R-G/B-G values exact");
    free(out);

    g_null_bs_ptr = 1;
    out = NULL; len = 0;
    CHECK(nvx_encode_rgb(e, rgb, &out, &len, 0) == -6 && out == NULL && len == 0,
          "reject NULL bitstreamBufferPtr");
    g_null_bs_ptr = 0;
    g_encode_fail = 1;
    CHECK(nvx_encode_rgb(e, rgb, &out, &len, 0) == -3, "propagate encode error");
    CHECK(nvx_encode_rgb(NULL, rgb, &out, &len, 0) == -1, "reject NULL enc");
    nvx_destroy(e);
    CHECK(g_destroy_bs_cnt == 1 && g_unmap_cnt == 1 && g_unreg_cnt == 1 &&
          g_destroy_enc_cnt == 1 && g_mem_free_cnt == 1 && g_pctx_release_cnt == 1,
          "full destroy teardown");

    /* 5. NV12 fallback when lossless caps missing + PresetConfigEx fallback to PresetConfig. */
    reset_counters();
    g_cap_lossless = 0;
    g_preset_ex_fail = 1;
    NvxEnc *e2 = nvx_create(10, 6, 0, 0, 1, err, sizeof(err));
    CHECK(e2 != NULL, "create nv12 fallback");
    out = NULL; len = 0;
    CHECK(nvx_encode_rgb(e2, rgb, &out, &len, 1) == 0 && g_last_htod_sz == 64u * 9u,
          "nv12 staging buffer is pitch * 3*h/2");
    free(out);
    nvx_destroy(e2);

    printf("test_nvenc_unit: ALL PASS (real GPU memcmp==0 remains unverified)\n");
    return 0;
}
