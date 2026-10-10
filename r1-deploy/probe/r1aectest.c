// C2 real-room test: play a known signal on card2 (AK7755), capture card1 (MA4,
// 2ch@96k S32), unpack -> 4 mic + 2 ref, run libUniMicArray AEC on/off, print ERLE.
// READ-ONLY on /system. Requires card1 free (stop com.xiaozhi.cli first).
// Build: armv7a-linux-androideabi22-clang -O2 -o r1aectest r1aectest.c -ldl -lm -lpthread
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <dlfcn.h>
#include <math.h>
#include <pthread.h>
#include <unistd.h>

struct pcm;
#define PCM_IN  0x10000000u
#define PCM_OUT 0x20000000u

static struct pcm* (*pcm_open)(unsigned,unsigned,unsigned,void*);
static int (*pcm_is_ready)(struct pcm*);
static const char* (*pcm_get_error)(struct pcm*);
static int (*pcm_read)(struct pcm*,void*,unsigned);
static int (*pcm_write)(struct pcm*,void*,unsigned);
static int (*pcm_close)(struct pcm*);

static volatile int g_play=1;

static void* play_thread(void* arg){
    struct pcm* p=(struct pcm*)arg;
    unsigned cfg[9]={2,48000,1024,4,0,1024,8192,0,0};  // 2ch,48k,S16
    (void)cfg;
    int16_t buf[1024*2];
    unsigned seed=1234;
    while(g_play){
        for(int i=0;i<1024*2;i++){ seed=seed*1103515245u+12345u; buf[i]=(int16_t)(((seed>>16)&0xffff)-32768)/4; }
        if(!p||pcm_write(p,buf,sizeof(buf))<0){ usleep(10000); }
    }
    return NULL;
}

// v2 unpack: 12-word group -> 1 sample x (4 mic + 2 ref). tag=(w>>8)&0xff, s=w>>16.
static int unpack(const uint32_t* w, int nw, int off, int16_t* mic4, int16_t* ref2, int maxframes){
    int nf=0;
    for(int g=0; (g+1)*12+off<=nw && nf<maxframes; g++){
        int16_t m[4]={0,0,0,0}, r[2]={0,0};
        for(int i=0;i<12;i++){
            uint32_t v=w[g*12+i+off];
            int tag=(v>>8)&0xff; int16_t s=(int16_t)(v>>16);
            switch(tag){ case 0x00:m[0]=s;break; case 0x10:m[1]=s;break;
                case 0x80:m[2]=s;break; case 0x90:m[3]=s;break;
                case 0x50:r[0]=s;break; case 0x40:r[1]=s;break; }
        }
        for(int k=0;k<4;k++) mic4[nf*4+k]=m[k];
        ref2[nf*2+0]=r[0]; ref2[nf*2+1]=r[1];
        nf++;
    }
    return nf;
}

static double rms16(const int16_t* x,int n){ double s=0; for(int i=0;i<n;i++) s+=(double)x[i]*x[i]; return n?sqrt(s/n):0; }

typedef void* (*init_fn)(const char*);
typedef int   (*set_fn)(void*,int,int*);
typedef int   (*proc_fn)(void*,int16_t*,int,int16_t*,int,int16_t**,int16_t**,int*);

int main(void){
    void* t=dlopen("/system/lib/libtinyalsa.so",RTLD_NOW);
    if(!t){printf("tinyalsa: %s\n",dlerror());return 2;}
    pcm_open=dlsym(t,"pcm_open"); pcm_is_ready=dlsym(t,"pcm_is_ready");
    pcm_get_error=dlsym(t,"pcm_get_error"); pcm_read=dlsym(t,"pcm_read");
    pcm_write=dlsym(t,"pcm_write"); pcm_close=dlsym(t,"pcm_close");

    unsigned ccfg[9]={2,96000,2048,8,1,8,0x4000,8,1};   // card1: 2ch,96k,S32_LE
    struct pcm* cap=pcm_open(1,0,PCM_IN,ccfg);
    if(!cap||!pcm_is_ready(cap)){ printf("card1 open fail: %s\n", cap?pcm_get_error(cap):"null"); return 3; }
    printf("card1 capture opened\n");

    unsigned pcfg[9]={2,48000,1024,4,0,1024,8192,0,0};   // card2: 2ch,48k,S16
    struct pcm* pb=pcm_open(2,0,PCM_OUT,pcfg);
    printf("card2 playback %s\n", (pb&&pcm_is_ready(pb))?"opened":(pb?pcm_get_error(pb):"null"));

    pthread_t th; if(pb&&pcm_is_ready(pb)) pthread_create(&th,NULL,play_thread,pb);

    const int SECONDS=6;
    int per = 2048*2;                     // frames per read (channels=2)
    int nbytes = per*4;                   // S32
    int nread = (96000/per)*SECONDS;
    uint32_t* all=malloc((size_t)nbytes*(nread+4)); int total=0;
    for(int i=0;i<nread;i++){ int r=pcm_read(cap,&all[total/4],nbytes); if(r==0) total+=nbytes; }
    g_play=0; if(pb) pthread_join(th,NULL);
    printf("captured %d bytes (%d frames @96k)\n", total, total/8);

    const int MAXF=total/48;              // 12 words(48B) per output frame
    int16_t* mic4=malloc((size_t)MAXF*4*2); int16_t* ref2=malloc((size_t)MAXF*2*2);
    int nf=unpack(all,total/4,0,mic4,ref2,MAXF);
    printf("unpacked %d frames @16k; mic rms=%.1f ref rms=%.1f\n", nf, rms16(mic4,(size_t)nf*4), rms16(ref2,(size_t)nf*2));

    // algorithm
    void* h=dlopen("/system/lib/libUniMicArray.so",RTLD_NOW);
    init_fn init=dlsym(h,"Unisound_MicArray_Init"); set_fn set=dlsym(h,"Unisound_MicArray_Set");
    proc_fn proc=dlsym(h,"Unisound_MicArray_Process");

    double outrms[2]={0,0};
    for(int aec=0;aec<=1;aec++){
        void* p=init("/system/usr/uni_4mic_config/"); int v=aec; set(p,10,&v);
        int16_t *out=NULL,*ov=NULL; double es=0; long ec=0;
        for(int f=0; (f+1)*256<=nf; f++){
            int outlen=0;
            int rc=proc(p,mic4+(size_t)f*256*4,256,ref2+(size_t)f*256*2,1,&out,&ov,&outlen);
            if(rc||!out||outlen<=0) continue;
            if(f>nf/256/3){ double e=rms16(out,outlen); es+=e*e*outlen; ec+=outlen; }
        }
        outrms[aec]=ec?sqrt(es/ec):0;
        printf("AEC_ON=%d -> out_rms=%.1f\n",aec,outrms[aec]);
    }
    if(outrms[1]>0) printf("ERLE (AEC off/on) = %.1f dB\n", 20*log10(outrms[0]/outrms[1]));
    pcm_close(cap); if(pb) pcm_close(pb);
    return 0;
}
