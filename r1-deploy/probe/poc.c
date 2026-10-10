// Option-C PoC: drive the R1 built-in algorithm (libUniMicArray.so) directly and
// measure AEC echo suppression on a synthetic echo path. Read-only on the device.
// Build: armv7a-linux-androideabi22-clang -O2 -o poc poc.c -ldl -lm
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <dlfcn.h>
#include <math.h>

typedef void* (*init_fn)(const char*);
typedef int   (*get_fn)(void*, int, int*);
typedef int   (*set_fn)(void*, int, int*);
typedef int   (*proc_fn)(void*, int16_t*, int, int16_t*, int,
                         int16_t**, int16_t**, int*);

static double rms(const int16_t* x, int n, int stride) {
    double s = 0; int c = 0;
    for (int i = 0; i < n; i += stride) { s += (double)x[i]*x[i]; c++; }
    return c ? sqrt(s/c) : 0;
}

int main(void) {
    void* h = dlopen("/system/lib/libUniMicArray.so", RTLD_NOW);
    if (!h) { printf("dlopen: %s\n", dlerror()); return 2; }
    init_fn init = dlsym(h, "Unisound_MicArray_Init");
    set_fn  set  = dlsym(h, "Unisound_MicArray_Set");
    proc_fn proc = dlsym(h, "Unisound_MicArray_Process");
    void* p = init("/system/usr/uni_4mic_config/");
    if (!p) { printf("init failed\n"); return 3; }
    printf("init OK handle=%p\n", p);

    const int nmic = 4, F = 256, NFR = 200;        // 200 frames of 256
    const int N = F * NFR;
    int16_t* ref  = calloc(N, 2);
    int16_t* mic  = calloc(N*nmic, 2);
    int16_t* echo = calloc(N, 2);

    // reference: noise-ish multi-tone
    unsigned seed = 12345;
    for (int i = 0; i < N; i++) {
        seed = seed*1103515245u + 12345u;
        double n = ((seed>>16)&0xffff)/32768.0 - 1.0;
        ref[i] = (int16_t)(8000 * (0.6*sin(2*M_PI*440*i/16000.0) + 0.4*n));
    }
    // echo path: a few delayed taps
    const int taps[][2] = {{83,6000},{197,4200},{311,2600},{521,1500}};
    for (int i = 0; i < N; i++) {
        double e = 0;
        for (int t = 0; t < 4; t++) if (i-taps[t][0] >= 0) e += taps[t][1]*ref[i-taps[t][0]]/32768.0;
        echo[i] = (int16_t)fmax(-32000, fmin(32000, e));
    }
    // near-end: bursty tone in the second half (to see if it survives AEC)
    int16_t* near = calloc(N, 2);
    for (int i = N/2; i < N; i++) near[i] = (int16_t)(3000*sin(2*M_PI*1000*i/16000.0));

    for (int i = 0; i < N; i++) {
        int v = echo[i] + near[i];
        for (int m = 0; m < nmic; m++) {
            int mv = v + (m==1? echo[i]/8 : 0) - (m==2? echo[i]/8 : 0);
            mic[i*nmic+m] = (int16_t)fmax(-32000, fmin(32000, mv));
        }
    }

    for (int aec = 0; aec <= 1; aec++) {
        int one = aec, zero = 0;
        set(p, 10, aec ? &one : &zero);           // AEC_ON
        // flush by processing a silence pad first
        int16_t* out = NULL; int16_t* ovad = NULL;
        double esum = 0; int ecnt = 0, got = 0;
        for (int f = 0; f < NFR; f++) {
            int16_t* in = mic + f*F*nmic;
            int inlen = F*nmic;
            int outlen = 0;
            int r = proc(p, in, inlen, ref + f*F, 1, &out, &ovad, &outlen);
            if (r != 0) { if (f<3) printf("  proc ret=%d (frame %d)\n", r, f); continue; }
            if (f > 20 && out && outlen > 0) {     // skip AEC convergence
                esum += rms(out, outlen, 1)*rms(out, outlen, 1)*outlen; ecnt += outlen; got += outlen;
            }
        }
        double out_rms = ecnt ? sqrt(esum/ecnt) : 0;
        double in_rms  = rms(echo, N, 1);
        printf("AEC_ON=%d: out_samples=%d out_rms=%.1f  echo_in_rms=%.1f  ERLE=%.1f dB\n",
               aec, got, out_rms, in_rms, 20*log10(in_rms/fmax(1.0,out_rms)));
    }
    return 0;
}
