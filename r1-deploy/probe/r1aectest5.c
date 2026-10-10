// C2 v5: deterministic playback via tinyplay. Generate a known noise WAV (48k),
// play it, capture card1 (tinyalsa), unpack 4 mic, use the EXACT known sequence
// as echo_ref (delay-aligned), run libUniMicArray AEC off/on -> real ERLE.
// Build: armv7a-linux-androideabi22-clang -O2 -o r1aectest5 r1aectest5.c -ldl -lm
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <dlfcn.h>
#include <math.h>
#include <unistd.h>
#include <fcntl.h>

struct pcm;
#define PCM_IN 0x10000000u
static struct pcm*(*pcm_open)(unsigned,unsigned,unsigned,void*);
static int(*pcm_is_ready)(struct pcm*);static const char*(*pcm_get_error)(struct pcm*);
static int(*pcm_read)(struct pcm*,void*,unsigned);static int(*pcm_close)(struct pcm*);
#define N16 16000
static int16_t noise16[N16];
static double rms16(const int16_t*x,int n){double s=0;for(int i=0;i<n;i++)s+=(double)x[i]*x[i];return n?sqrt(s/n):0;}
typedef void*(*init_fn)(const char*);typedef int(*set_fn)(void*,int,int*);
typedef int(*proc_fn)(void*,int16_t*,int,int16_t*,int,int16_t**,int16_t**,int*);
static int unpack(const uint32_t*w,int nw,int16_t*mic4,int16_t*ref2,int maxf){
    int nf=0;for(int g=0;(g+1)*12<=nw&&nf<maxf;g++){int16_t m[4]={0,0,0,0},r[2]={0,0};
        for(int i=0;i<12;i++){uint32_t v=w[g*12+i];int tag=(v>>8)&0xff;int16_t s=(int16_t)(v>>16);
            switch(tag){case 0:m[0]=s;break;case 0x10:m[1]=s;break;case 0x80:m[2]=s;break;case 0x90:m[3]=s;break;case 0x50:r[0]=s;break;case 0x40:r[1]=s;break;}}
        for(int k=0;k<4;k++)mic4[nf*4+k]=m[k];ref2[nf*2]=r[0];ref2[nf*2+1]=r[1];nf++;}return nf;}
static double runaec(init_fn init,set_fn set,proc_fn proc,int16_t*mic4,int16_t*ref,int nf,int aec){
    void*p=init("/system/usr/uni_4mic_config/");int v=aec;set(p,10,&v);
    int16_t*out=NULL,*ov=NULL;double es=0;long ec=0;
    for(int f=0;(f+1)*256<=nf;f++){int ol=0;if(proc(p,mic4+(size_t)f*256*4,256,ref+(size_t)f*256*2,1,&out,&ov,&ol))continue;
        if(!out||ol<=0)continue;if(f>nf/256/3){double e=rms16(out,ol);es+=e*e*ol;ec+=ol;}}
    return ec?sqrt(es/ec):0;}
static void write_wav(const char*path,const int16_t*st,int nfr){ // 2ch,48k,16bit
    int data=nfr*4; int fd=open(path,O_WRONLY|O_CREAT|O_TRUNC,0644); if(fd<0)return;
    uint8_t h[44]={'R','I','F','F'}; int sz=36+data; memcpy(h+4,&sz,4); memcpy(h+8,"WAVEfmt ",8);
    int s16=16,one=1,ch=2,rate=48000,br=48000*4; short ba=4,bits=16;
    memcpy(h+16,&s16,4); memcpy(h+20,&one,2); memcpy(h+22,&ch,2); memcpy(h+24,&rate,4);
    memcpy(h+28,&br,4); memcpy(h+32,&ba,2); memcpy(h+34,&bits,2); memcpy(h+36,"data",4); memcpy(h+40,&data,4);
    write(fd,h,44); write(fd,st,data); close(fd);}
int main(void){
    void*t=dlopen("/system/lib/libtinyalsa.so",RTLD_NOW);
    pcm_open=dlsym(t,"pcm_open");pcm_is_ready=dlsym(t,"pcm_is_ready");pcm_get_error=dlsym(t,"pcm_get_error");
    pcm_read=dlsym(t,"pcm_read");pcm_close=dlsym(t,"pcm_close");
    unsigned s=777; for(int i=0;i<N16;i++){s=s*1103515245u+12345u;noise16[i]=(int16_t)(((s>>16)&0xffff)-32768);}
    // WAV: noise16 upsampled x3 (zero-order), stereo, repeated 6x = 6s
    int nfr=N16*3*6; int16_t* st=malloc((size_t)nfr*4);
    for(int rep=0;rep<6;rep++)for(int i=0;i<N16;i++)for(int k=0;k<3;k++){int f=(rep*N16+i)*3+k; st[f*2]=noise16[i];st[f*2+1]=noise16[i];}
    write_wav("/data/local/tmp/t.wav",st,nfr);
    unsigned ccfg[9]={2,96000,2048,8,1,8,0x4000,8,1};
    struct pcm*cap=pcm_open(1,0,PCM_IN,ccfg);
    if(!cap||!pcm_is_ready(cap)){printf("card1 fail:%s\n",cap?pcm_get_error(cap):"null");return 3;}
    printf("card1 ok; starting tinyplay\n");
    system("tinyplay -D 2 /data/local/tmp/t.wav >/dev/null 2>&1 &");
    usleep(300000);
    const int SECONDS=6,per=2048*2,nbytes=per*4,nread=(96000/per)*SECONDS;
    uint32_t*all=malloc((size_t)nbytes*(nread+4));int total=0;
    for(int i=0;i<nread;i++){if(pcm_read(cap,&all[total/4],nbytes)==0)total+=nbytes;}
    const int MAXF=total/48;int16_t*mic4=malloc((size_t)MAXF*8);int16_t*ref2=malloc((size_t)MAXF*4);
    int nf=unpack(all,total/4,mic4,ref2,MAXF);
    printf("captured %d bytes nf=%d mic_rms=%.1f ref_rms=%.1f\n",total,nf,rms16(mic4,(size_t)nf*4),rms16(ref2,(size_t)nf*2));
    int bestp=0;double bestc=0;
    for(int p=0;p<N16;p+=4){double num=0,da=0,db=0;for(int k=0;k<nf;k+=4){int a=mic4[(size_t)k*4],b=noise16[(k+p)%N16];num+=(double)a*b;da+=(double)a*a;db+=(double)b*b;}
        double c=num/(sqrt(da*db)+1e-9);if(fabs(c)>fabs(bestc)){bestc=c;bestp=p;}}
    int16_t*sref=malloc((size_t)nf*4);for(int k=0;k<nf;k++){int16_t r=noise16[(k+bestp)%N16];sref[k*2]=r;sref[k*2+1]=r;}
    void*h=dlopen("/system/lib/libUniMicArray.so",RTLD_NOW);
    init_fn init=dlsym(h,"Unisound_MicArray_Init");set_fn set=dlsym(h,"Unisound_MicArray_Set");proc_fn proc=dlsym(h,"Unisound_MicArray_Process");
    double o0=runaec(init,set,proc,mic4,sref,nf,0),o1=runaec(init,set,proc,mic4,sref,nf,1);
    printf("phase=%d corr=%.3f (%.1fms) | AECoff=%.1f AECon=%.1f | ERLE=%.1f dB\n",bestp,bestc,bestp*1000.0/16000,o0,o1,o1>0?20*log10(o0/o1):0);
    pcm_close(cap);return 0;
}
