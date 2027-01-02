/* Smoke test: NVENC H.264 lossless + NV12 on 640x480.
 * Requires libnvidia-encode.so + CUDA + libxeno_nvenc.so.
 * Build: gcc -O2 -I../video test_nvenc_smoke.c -L../video -lxeno_nvenc -o test_nvenc_smoke -ldl -lcuda
 */
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "xeno_nvenc.h"

int main(void){
    char err[256] = {0};
    int W = 640, H = 480;
    NvxEnc *e = nvx_create(W, H, 30, 0, 1, err, sizeof(err));
    if(!e){ printf("FAIL create lossless: %s\n", err); return 1; }
    if(nvx_width(e) != W || nvx_height(e) != H || nvx_codec(e) != 0){
        printf("FAIL geometry/codec\n"); nvx_destroy(e); return 1;
    }
    uint8_t *rgb = malloc((size_t)W * H * 3);
    if(!rgb){ printf("FAIL malloc\n"); nvx_destroy(e); return 1; }
    for(int y=0;y<H;y++) for(int x=0;x<W;x++){
        uint8_t *p = rgb + 3*((size_t)y*W + x);
        p[0]=(uint8_t)(x*2+y); p[1]=(uint8_t)((x^y)*3); p[2]=(uint8_t)(x*3+y*2+17);
    }
    uint8_t *out = NULL; size_t len = 0;
    if(nvx_encode_rgb(e, rgb, &out, &len, 1) != 0 || !out || len < 4 ||
       out[0] != 0 || out[1] != 0 || out[2] != 0 || out[3] != 1){
        printf("FAIL lossless encode (len=%zu)\n", len); free(out); free(rgb); nvx_destroy(e); return 1;
    }
    printf("lossless frame0: %zu bytes (Annex-B %02x%02x%02x%02x)\n",
           len, out[0], out[1], out[2], out[3]);
    free(out);
    out = NULL; len = 0;
    if(nvx_encode_rgb(e, rgb, &out, &len, 0) != 0 || !out || len == 0){
        printf("FAIL lossless P-frame\n"); free(out); free(rgb); nvx_destroy(e); return 1;
    }
    printf("lossless P-frame: %zu bytes\n", len);
    free(out); free(rgb); nvx_destroy(e);

    NvxEnc *e2 = nvx_create(W, H, 30, 0, 0, err, sizeof(err));
    if(!e2){ printf("FAIL create nv12: %s\n", err); return 1; }
    rgb = malloc((size_t)W * H * 3);
    if(!rgb){ printf("FAIL malloc\n"); nvx_destroy(e2); return 1; }
    memset(rgb, 120, (size_t)W * H * 3);
    out = NULL; len = 0;
    if(nvx_encode_rgb(e2, rgb, &out, &len, 1) != 0 || !out || len == 0){
        printf("FAIL nv12 encode\n"); free(out); free(rgb); nvx_destroy(e2); return 1;
    }
    printf("nv12 frame: %zu bytes\n", len);
    free(out); free(rgb); nvx_destroy(e2);
    printf("NVENC SMOKE: PASS\n");
    return 0;
}
