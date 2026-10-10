// Option-C PoC v3: correct I/O format from mic_array_thread_proc (0x243e):
//   Process(handle, in, in_len=256, echo_ref, is_waked, &out_asr, &out_vad, &out_len)
//   in       = interleaved 4 mic x 256 frames (1024 int16)
//   echo_ref = interleaved 2 ref x 256 frames ( 512 int16)
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <dlfcn.h>
#include <math.h>

typedef void* (*init_fn)(const char*);
typedef int   (*set_fn)(void*, int, int*);
typedef int   (*proc_fn)(void*, int16_t*, int, int16_t*, int, int16_t**, int16_t**, int*);

static double rms16(const int16_t* x, int n){ double s=0; for(int i=0;i<n;i++) s+=(double)x[i]*x[i]; return n?sqrt(s/n):0; }

int main(void) {
    void* h = dlopen("/system/lib/libUniMicArray.so", RTLD_NOW);
    init_fn init = dlsym(h, "Unisound_MicArray_Init");
    set_fn  set  = dlsym(h, "Unisound_MicArray_Set");
    proc_fn proc = dlsym(h, "Unisound_MicArray_Process");

    const int F=256, NFR=500, N=F*NFR, nmic=4, nref=2;
    int16_t* ref = calloc(N,2);
    int16_t* mic = calloc((size_t)N*nmic,2);
    int16_t* eref= calloc((size_t)N*nref,2);
    unsigned seed=999;
    for (int i=0;i<N;i++){ seed=seed*1103515245u+12345u; double n=((seed>>16)&0xffff)/32768.0-1.0;
        ref[i]=(int16_t)(9000*(0.5*sin(2*M_PI*500*i/16000.0)+0.5*n)); }
    const int dly[4]={60,140,220,300}; const double g[4]={0.55,0.45,0.65,0.40};
    for (int m=0;m<nmic;m++) for(int i=0;i<N;i++){ double e=(i-dly[m]>=0)?g[m]*ref[i-dly[m]]:0;
        mic[(size_t)i*nmic+m]=(int16_t)fmax(-32000,fmin(32000,e)); }
    for (int i=0;i<N;i++){ eref[i*nref+0]=ref[i]; eref[i*nref+1]=ref[i]; }   // 2 speaker ref ch

    printf("echo-only; out_rms(AEC on) should be << out_rms(AEC off)\n");
    for (int aec=0;aec<=1;aec++){
        void* p = init("/system/usr/uni_4mic_config/");
        int v=aec; set(p,10,&v);
        int16_t *out=NULL,*ovad=NULL; double esum=0; long ecnt=0; int okcalls=0;
        for (int f=0; f<NFR; f++){
            int16_t* in = mic + (size_t)f*F*nmic;
            int16_t* r  = eref + (size_t)f*F*nref;
            int outlen=0;
            int rc = proc(p, in, F, r, 1, &out, &ovad, &outlen);
            if (rc!=0 || !out || outlen<=0) continue;
            okcalls++;
            if (f>150){ double e=rms16(out,outlen); esum+=e*e*outlen; ecnt+=outlen; }
        }
        double o=ecnt?sqrt(esum/ecnt):0;
        printf("AEC_ON=%d: calls=%d out_samples=%ld out_rms=%8.1f  echo_in_rms=%8.1f\n",
               aec, okcalls, ecnt, o, rms16(mic, N*nmic));
    }
    return 0;
}
