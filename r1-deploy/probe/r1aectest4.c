// C2 v4: software-reference test. OpenSL plays a FIXED 1s noise block (looped),
// capture card1, unpack 4 mic, find the echo delay by correlating with the known
// block, feed the delay-aligned block as echo_ref to the algorithm, AEC off/on.
// Build: armv7a-linux-androideabi22-clang -O2 -o r1aectest4 r1aectest4.c -ldl -lm -lOpenSLES
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <dlfcn.h>
#include <math.h>
#include <unistd.h>
#include <fcntl.h>
#include <SLES/OpenSLES.h>
#include <SLES/OpenSLES_Android.h>

struct pcm;
#define PCM_IN 0x10000000u
static struct pcm*(*pcm_open)(unsigned,unsigned,unsigned,void*);
static int(*pcm_is_ready)(struct pcm*); static const char*(*pcm_get_error)(struct pcm*);
static int(*pcm_read)(struct pcm*,void*,unsigned); static int(*pcm_close)(struct pcm*);

#define N16 16000
static int16_t ref16[N16];                 // known 1s @16k
static int16_t playbuf[N16*2];             // stereo 16k (known noise)
// OpenSL
static SLObjectItf engObj,mixObj,playObj; static SLEngineItf eng; static SLPlayItf play;
static SLAndroidSimpleBufferQueueItf q;
#define NBUF 4
static int16_t* pb[NBUF]; static int pbSamples; static int g_slice=0;
static void qcb(SLAndroidSimpleBufferQueueItf bq,void*c){(void)c; (*bq)->Enqueue(bq,pb[g_slice],pbSamples*2*2); g_slice=(g_slice+1)%NBUF;}
static int opensl(void){
    if(slCreateEngine(&engObj,0,NULL,0,NULL,NULL)!=SL_RESULT_SUCCESS)return -1;
    (*engObj)->Realize(engObj,SL_BOOLEAN_FALSE);(*engObj)->GetInterface(engObj,SL_IID_ENGINE,&eng);
    (*eng)->CreateOutputMix(eng,&mixObj,0,NULL,NULL);(*mixObj)->Realize(mixObj,SL_BOOLEAN_FALSE);
    SLDataLocator_AndroidSimpleBufferQueue loc={SL_DATALOCATOR_ANDROIDSIMPLEBUFFERQUEUE,NBUF};
    SLDataFormat_PCM fmt={SL_DATAFORMAT_PCM,2,SL_SAMPLINGRATE_16,SL_PCMSAMPLEFORMAT_FIXED_16,SL_PCMSAMPLEFORMAT_FIXED_16,SL_SPEAKER_FRONT_LEFT|SL_SPEAKER_FRONT_RIGHT,SL_BYTEORDER_LITTLEENDIAN};
    SLDataSource src={&loc,&fmt}; SLDataLocator_OutputMix om={SL_DATALOCATOR_OUTPUTMIX,mixObj}; SLDataSink snk={&om,NULL};
    const SLInterfaceID ids[]={SL_IID_ANDROIDSIMPLEBUFFERQUEUE};const SLboolean req[]={SL_BOOLEAN_TRUE};
    if((*eng)->CreateAudioPlayer(eng,&playObj,&src,&snk,1,ids,req)!=SL_RESULT_SUCCESS)return -1;
    (*playObj)->Realize(playObj,SL_BOOLEAN_FALSE);(*playObj)->GetInterface(playObj,SL_IID_PLAY,&play);
    (*playObj)->GetInterface(playObj,SL_IID_ANDROIDSIMPLEBUFFERQUEUE,&q);(*q)->RegisterCallback(q,qcb,NULL);
    pbSamples=N16/NBUF;
    for(int i=0;i<NBUF;i++) pb[i]=playbuf+i*pbSamples*2;   // stereo slice
    for(int i=0;i<NBUF;i++) qcb(q,NULL);
    (*play)->SetPlayState(play,SL_PLAYSTATE_PLAYING);
    return 0;
}
static double rms16(const int16_t*x,int n){double s=0;for(int i=0;i<n;i++)s+=(double)x[i]*x[i];return n?sqrt(s/n):0;}
typedef void*(*init_fn)(const char*);typedef int(*set_fn)(void*,int,int*);
typedef int(*proc_fn)(void*,int16_t*,int,int16_t*,int,int16_t**,int16_t**,int*);
static int unpack(const uint32_t*w,int nw,int16_t*mic4,int16_t*ref2,int maxf){
    int nf=0;for(int g=0;(g+1)*12<=nw&&nf<maxf;g++){int16_t m[4]={0,0,0,0},r[2]={0,0};
        for(int i=0;i<12;i++){uint32_t v=w[g*12+i];int tag=(v>>8)&0xff;int16_t s=(int16_t)(v>>16);
            switch(tag){case 0:m[0]=s;break;case 0x10:m[1]=s;break;case 0x80:m[2]=s;break;case 0x90:m[3]=s;break;case 0x50:r[0]=s;break;case 0x40:r[1]=s;break;}}
        for(int k=0;k<4;k++)mic4[nf*4+k]=m[k];ref2[nf*2]=r[0];ref2[nf*2+1]=r[1];nf++;}
    return nf;}
static double runaec(init_fn init,set_fn set,proc_fn proc,int16_t*mic4,int16_t*ref,int nf,int aec){
    void*p=init("/system/usr/uni_4mic_config/");int v=aec;set(p,10,&v);
    int16_t*out=NULL,*ov=NULL;double es=0;long ec=0;
    for(int f=0;(f+1)*256<=nf;f++){int ol=0;if(proc(p,mic4+(size_t)f*256*4,256,ref+(size_t)f*256*2,1,&out,&ov,&ol))continue;
        if(!out||ol<=0)continue;if(f>nf/256/3){double e=rms16(out,ol);es+=e*e*ol;ec+=ol;}}
    return ec?sqrt(es/ec):0;}
int main(void){
    void*t=dlopen("/system/lib/libtinyalsa.so",RTLD_NOW);
    pcm_open=dlsym(t,"pcm_open");pcm_is_ready=dlsym(t,"pcm_is_ready");pcm_get_error=dlsym(t,"pcm_get_error");
    pcm_read=dlsym(t,"pcm_read");pcm_close=dlsym(t,"pcm_close");
    // build known noise: ref16 (seed) -> upsampled x3 to 48k stereo
    unsigned s=777; for(int i=0;i<N16;i++){s=s*1103515245u+12345u;ref16[i]=(int16_t)(((s>>16)&0xffff)-32768);}
    for(int i=0;i<N16;i++){ playbuf[i*2]=ref16[i]; playbuf[i*2+1]=ref16[i]; }
    unsigned ccfg[9]={2,96000,2048,8,1,8,0x4000,8,1};
    struct pcm* cap=pcm_open(1,0,PCM_IN,ccfg);
    if(!cap||!pcm_is_ready(cap)){printf("card1 fail:%s\n",cap?pcm_get_error(cap):"null");return 3;}
    int sl=opensl(); printf("card1 ok; opensl %s\n",sl==0?"ok":"FAIL");
    const int SECONDS=6,per=2048*2,nbytes=per*4,nread=(96000/per)*SECONDS;
    uint32_t* all=malloc((size_t)nbytes*(nread+4));int total=0;
    for(int i=0;i<nread;i++){if(pcm_read(cap,&all[total/4],nbytes)==0)total+=nbytes;}
    (*play)->SetPlayState(play,SL_PLAYSTATE_STOPPED);
    const int MAXF=total/48;int16_t*mic4=malloc((size_t)MAXF*8);int16_t*ref2=malloc((size_t)MAXF*4);
    int nf=unpack(all,total/4,mic4,ref2,MAXF);
    printf("captured %d bytes, %d frames; mic_rms=%.1f\n",total,nf,rms16(mic4,(size_t)nf*4));
    // delay search: phase p over N16 such that mic0[k] ~ ref16[(k+p)%N16]
    int bestp=0;double bestc=0;
    for(int p=0;p<N16;p+=8){ double num=0,da=0,db=0;
        for(int k=0;k<nf;k+=4){ int a=mic4[(size_t)k*4], b=ref16[(k+p)%N16]; num+=(double)a*b; da+=(double)a*a; db+=(double)b*b; }
        double c=num/(sqrt(da*db)+1e-9); if(fabs(c)>fabs(bestc)){bestc=c;bestp=p;} }
    printf("best phase=%d corr=%.3f (%.1f ms)\n",bestp,bestc,bestp*1000.0/16000);
    // build aligned software ref (2ch)
    int16_t* sref=malloc((size_t)nf*2*2);
    for(int k=0;k<nf;k++){int16_t r=ref16[(k+bestp)%N16];sref[k*2]=r;sref[k*2+1]=r;}
    void*h=dlopen("/system/lib/libUniMicArray.so",RTLD_NOW);
    init_fn init=dlsym(h,"Unisound_MicArray_Init");set_fn set=dlsym(h,"Unisound_MicArray_Set");proc_fn proc=dlsym(h,"Unisound_MicArray_Process");
    double o0=runaec(init,set,proc,mic4,sref,nf,0);
    double o1=runaec(init,set,proc,mic4,sref,nf,1);
    printf("software-ref: AECoff=%.1f AECon=%.1f ERLE=%.1f dB  (mic_rms=%.1f)\n",o0,o1,o1>0?20*log10(o0/o1):0,rms16(mic4,(size_t)nf*4));
    pcm_close(cap);return 0;
}
