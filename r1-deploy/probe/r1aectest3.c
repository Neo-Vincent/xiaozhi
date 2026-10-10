// C2 v3: playback via OpenSL ES (drives speaker + codec mixer), capture card1
// via tinyalsa (app must be stopped), unpack, run libUniMicArray AEC off/on.
// Build: armv7a-linux-androideabi22-clang -O2 -o r1aectest3 r1aectest3.c -ldl -lm
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <dlfcn.h>
#include <math.h>
#include <pthread.h>
#include <unistd.h>
#include <fcntl.h>
#include <SLES/OpenSLES.h>
#include <SLES/OpenSLES_Android.h>

struct pcm;
#define PCM_IN 0x10000000u
static struct pcm*(*pcm_open)(unsigned,unsigned,unsigned,void*);
static int(*pcm_is_ready)(struct pcm*); static const char*(*pcm_get_error)(struct pcm*);
static int(*pcm_read)(struct pcm*,void*,unsigned); static int(*pcm_close)(struct pcm*);
static double rms16(const int16_t*x,int n){double s=0;for(int i=0;i<n;i++)s+=(double)x[i]*x[i];return n?sqrt(s/n):0;}

// ---- OpenSL playback ----
#define NBUF 4
static SLObjectItf engObj, mixObj, playObj; static SLEngineItf eng; static SLPlayItf play;
static SLAndroidSimpleBufferQueueItf q; static int16_t* pbuf[NBUF]; static int pbufBytes; static unsigned g_seed=1234;
static void fill(int16_t* b,int n){ for(int i=0;i<n;i++){ g_seed=g_seed*1103515245u+12345u; b[i]=(int16_t)((g_seed>>16)&0xffff); } }
static void qcb(SLAndroidSimpleBufferQueueItf bq,void* ctx){ (void)ctx;
    static int idx=0; int16_t* b=pbuf[idx]; fill(b,pbufBytes/2); idx=(idx+1)%NBUF;
    (*bq)->Enqueue(bq,b,pbufBytes);
}
static int opensl_start(void){
    if(slCreateEngine(&engObj,0,NULL,0,NULL,NULL)!=SL_RESULT_SUCCESS)return -1;
    (*engObj)->Realize(engObj,SL_BOOLEAN_FALSE); (*engObj)->GetInterface(engObj,SL_IID_ENGINE,&eng);
    (*eng)->CreateOutputMix(eng,&mixObj,0,NULL,NULL); (*mixObj)->Realize(mixObj,SL_BOOLEAN_FALSE);
    SLDataLocator_AndroidSimpleBufferQueue loc={SL_DATALOCATOR_ANDROIDSIMPLEBUFFERQUEUE,NBUF};
    SLDataFormat_PCM fmt={SL_DATAFORMAT_PCM,2,SL_SAMPLINGRATE_48,SL_PCMSAMPLEFORMAT_FIXED_16,SL_PCMSAMPLEFORMAT_FIXED_16,SL_SPEAKER_FRONT_LEFT|SL_SPEAKER_FRONT_RIGHT,SL_BYTEORDER_LITTLEENDIAN};
    SLDataSource src={&loc,&fmt};
    SLDataLocator_OutputMix om={SL_DATALOCATOR_OUTPUTMIX,mixObj}; SLDataSink snk={&om,NULL};
    const SLInterfaceID ids[]={SL_IID_ANDROIDSIMPLEBUFFERQUEUE}; const SLboolean req[]={SL_BOOLEAN_TRUE};
    if((*eng)->CreateAudioPlayer(eng,&playObj,&src,&snk,1,ids,req)!=SL_RESULT_SUCCESS)return -1;
    (*playObj)->Realize(playObj,SL_BOOLEAN_FALSE);
    (*playObj)->GetInterface(playObj,SL_IID_PLAY,&play);
    (*playObj)->GetInterface(playObj,SL_IID_ANDROIDSIMPLEBUFFERQUEUE,&q);
    (*q)->RegisterCallback(q,qcb,NULL);
    pbufBytes=2048*2*2;
    for(int i=0;i<NBUF;i++) pbuf[i]=malloc(pbufBytes);
    for(int i=0;i<NBUF;i++) qcb(q,NULL);   // prime
    (*play)->SetPlayState(play,SL_PLAYSTATE_PLAYING);
    return 0;
}

typedef void*(*init_fn)(const char*); typedef int(*set_fn)(void*,int,int*);
typedef int(*proc_fn)(void*,int16_t*,int,int16_t*,int,int16_t**,int16_t**,int*);
static int unpack(const uint32_t*w,int nw,int off,int16_t*mic4,int16_t*ref2,int maxf){
    int nf=0; for(int g=0;(g+1)*12+off<=nw&&nf<maxf;g++){ int16_t m[4]={0,0,0,0},r[2]={0,0};
        for(int i=0;i<12;i++){uint32_t v=w[g*12+i+off];int tag=(v>>8)&0xff;int16_t s=(int16_t)(v>>16);
            switch(tag){case 0:m[0]=s;break;case 0x10:m[1]=s;break;case 0x80:m[2]=s;break;case 0x90:m[3]=s;break;case 0x50:r[0]=s;break;case 0x40:r[1]=s;break;}}
        for(int k=0;k<4;k++)mic4[nf*4+k]=m[k]; ref2[nf*2]=r[0]; ref2[nf*2+1]=r[1]; nf++; }
    return nf; }
static double runaec(init_fn init,set_fn set,proc_fn proc,int16_t*mic4,int16_t*ref2,int nf,int aec){
    void* p=init("/system/usr/uni_4mic_config/"); int v=aec; set(p,10,&v);
    int16_t*out=NULL,*ov=NULL;double es=0;long ec=0;
    for(int f=0;(f+1)*256<=nf;f++){int ol=0; if(proc(p,mic4+(size_t)f*256*4,256,ref2+(size_t)f*256*2,1,&out,&ov,&ol))continue;
        if(!out||ol<=0)continue; if(f>nf/256/3){double e=rms16(out,ol);es+=e*e*ol;ec+=ol;}}
    return ec?sqrt(es/ec):0; }

int main(void){
    void*t=dlopen("/system/lib/libtinyalsa.so",RTLD_NOW);
    pcm_open=dlsym(t,"pcm_open");pcm_is_ready=dlsym(t,"pcm_is_ready");pcm_get_error=dlsym(t,"pcm_get_error");
    pcm_read=dlsym(t,"pcm_read");pcm_close=dlsym(t,"pcm_close");
    unsigned ccfg[9]={2,96000,2048,8,1,8,0x4000,8,1};
    struct pcm* cap=pcm_open(1,0,PCM_IN,ccfg);
    if(!cap||!pcm_is_ready(cap)){printf("card1 fail: %s\n",cap?pcm_get_error(cap):"null");return 3;}
    int sl=opensl_start(); printf("card1 ok; opensl %s\n", sl==0?"ok":"FAIL");
    const int SECONDS=6, per=2048*2, nbytes=per*4, nread=(96000/per)*SECONDS;
    uint32_t* all=malloc((size_t)nbytes*(nread+4)); int total=0;
    for(int i=0;i<nread;i++){ if(pcm_read(cap,&all[total/4],nbytes)==0) total+=nbytes; }
    (*play)->SetPlayState(play,SL_PLAYSTATE_STOPPED);
    printf("captured %d bytes\n",total);
    void*h=dlopen("/system/lib/libUniMicArray.so",RTLD_NOW);
    init_fn init=dlsym(h,"Unisound_MicArray_Init");set_fn set=dlsym(h,"Unisound_MicArray_Set");proc_fn proc=dlsym(h,"Unisound_MicArray_Process");
    int nf=unpack(all,total/4,0,malloc((size_t)(total/48)*8),malloc((size_t)(total/48)*4),(total/48)); // sizing alloc (leak ok)
    // proper run
    const int MAXF=total/48; int16_t*mic4=malloc((size_t)MAXF*8); int16_t*ref2=malloc((size_t)MAXF*4);
    nf=unpack(all,total/4,0,mic4,ref2,MAXF);
    double m=rms16(mic4,(size_t)nf*4), r=rms16(ref2,(size_t)nf*2);
    { int fd=open("/data/local/tmp/cap3.raw",O_WRONLY|O_CREAT|O_TRUNC,0644); if(fd>=0){write(fd,all,total);close(fd);} 
      double bestc=0; int bestlag=0;
      for(int lag=0;lag<40000;lag+=4){ int n=nf-lag; if(n<8000)break;
        double mc=0,rc=0,cc=0; for(int i=0;i<n;i++){double a=mic4[(size_t)(i+lag)*4],b=ref2[(size_t)i*2]; mc+=a*a;rc+=b*b;cc+=a*b;}
        double c=cc/(sqrt(mc*rc)+1e-9); if(fabs(c)>fabs(bestc)){bestc=c;bestlag=lag;} }
      printf("mic0<=>ref0 best corr=%.3f at lag=%d samples (%.1f ms)\n",bestc,bestlag,bestlag*1000.0/16000.0); }
    double o0=runaec(init,set,proc,mic4,ref2,nf,0), o1=runaec(init,set,proc,mic4,ref2,nf,1);
    printf("frames=%d mic_rms=%.1f ref_rms=%.1f | AECoff=%.1f AECon=%.1f | ERLE=%.1f dB\n",
           nf,m,r,o0,o1,o1>0?20*log10(o0/o1):0);
    pcm_close(cap);
    return 0;
}
