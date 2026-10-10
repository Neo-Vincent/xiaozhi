// Option-C PoC v2: find the correct Unisound_MicArray_Process I/O layout by
// testing combos on a synthetic echo-only signal with DISTINCT per-mic echo
// paths (so beamforming alone cannot null it; only AEC with the reference can).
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

static set_fn g_set;
static const int nmic=4, nref=2, F=256, NFR=120;
static int16_t *ref, *near_, *mic4, *mic6;

static void run_combo(const char* tag, void* p, proc_fn proc, int in_ch, int in_len_mode,
                      int ref_mode, int aec) {
    int one=aec, zero=0;
    g_set(p, 10, aec?&one:&zero);
    // reset algorithm state
    // (no public Reset exposed here; re-init is done by caller per combo)
    int16_t* out=NULL; int16_t* vad=NULL;
    double esum=0; long ecnt=0;
    for (int f=0; f<NFR; f++) {
        int16_t* in;
        int inlen;
        if (in_ch==4) { in = mic4 + f*F*4; inlen = (in_len_mode==0)? F*4 : F; }
        else          { in = mic6 + f*F*6; inlen = (in_len_mode==0)? F*6 : F; }
        int16_t* eref = NULL;
        if (ref_mode==1) eref = ref + f*F;
        else if (ref_mode==2) eref = ref + f*F;      // 2ch: caller duplicates below
        else if (ref_mode==3) eref = in + 4;         // points into 6ch mic+ref (ref at ch4)
        int outlen=0;
        int r = proc(p, in, inlen, eref, 1, &out, &vad, &outlen);
        if (r!=0 || !out || outlen<=0) continue;
        if (f>30) { double e=rms16(out,outlen); esum+=e*e*outlen; ecnt+=outlen; }
    }
    double o = ecnt? sqrt(esum/ecnt) : 0;
    printf("  %-22s AEC=%d -> out_rms=%8.1f\n", tag, aec, o);
}

int main(void) {
    void* h = dlopen("/system/lib/libUniMicArray.so", RTLD_NOW);
    init_fn init = dlsym(h, "Unisound_MicArray_Init");
    g_set  = dlsym(h, "Unisound_MicArray_Set");
    proc_fn proc = dlsym(h, "Unisound_MicArray_Process");

    const int N = F*NFR;
    ref  = calloc(N,2); near_ = calloc(N,2);
    mic4 = calloc(N*4,2); mic6 = calloc(N*6,2);
    unsigned seed=999;
    for (int i=0;i<N;i++){ seed=seed*1103515245u+12345u; double n=((seed>>16)&0xffff)/32768.0-1.0;
        ref[i]=(int16_t)(9000*(0.5*sin(2*M_PI*500*i/16000.0)+0.5*n)); }
    // distinct echo path per mic
    const int dly[4]={60,140,220,300}; const double g[4]={0.55,0.45,0.65,0.4};
    for (int m=0;m<4;m++) for(int i=0;i<N;i++){ double e = (i-dly[m]>=0)? g[m]*ref[i-dly[m]] : 0;
        int v=(int)fmax(-32000,fmin(32000,e)); mic4[i*4+m]=(int16_t)v; mic6[i*6+m]=(int16_t)v; }
    // ref channels in mic6 (ch4,ch5) = the speaker reference (same as ref)
    for (int i=0;i<N;i++){ mic6[i*6+4]=ref[i]; mic6[i*6+5]=ref[i]; }

    struct { const char* tag; int in_ch; int lm; int rm; } combos[] = {
        {"4ch inlen=F*4 ref=mono", 4,0,1},
        {"4ch inlen=F   ref=mono", 4,1,1},
        {"4ch inlen=F*4 ref=2ch ", 4,0,2},
        {"4ch inlen=F*4 ref=NULL", 4,0,0},
        {"6ch inlen=F*6 ref=in+4", 6,0,3},
        {"6ch inlen=F*6 ref=NULL", 6,0,0},
        {"6ch inlen=F   ref=NULL", 6,1,0},
    };
    printf("echo-only signal; out_rms_with_AEC should be << out_rms_without_AEC\n");
    for (unsigned c=0;c<sizeof(combos)/sizeof(combos[0]);c++){
        printf("[%s]\n", combos[c].tag);
        for (int aec=0;aec<=1;aec++){
            void* p = init("/system/usr/uni_4mic_config/");
            if(!p){printf("  init fail\n");break;}
            run_combo(combos[c].tag,p,proc,combos[c].in_ch,combos[c].lm,combos[c].rm,aec);
            // free? leak ok for probe
        }
    }
    return 0;
}
