// C2 v2: save raw card1 capture, boost playback, try all 12 unpack offsets.
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <dlfcn.h>
#include <math.h>
#include <pthread.h>
#include <unistd.h>
#include <fcntl.h>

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
static void* play_thread(void* a){
    struct pcm* p=(struct pcm*)a; int16_t buf[2048]; unsigned s=1234;
    while(g_play){ for(int i=0;i<2048;i++){ s=s*1103515245u+12345u; buf[i]=(int16_t)((s>>16)&0xffff);}
        if(!p||pcm_write(p,buf,sizeof(buf))<0) usleep(10000); }
    return NULL;
}
static double rms16(const int16_t* x,int n){ double s=0; for(int i=0;i<n;i++) s+=(double)x[i]*x[i]; return n?sqrt(s/n):0; }
typedef void*(*init_fn)(const char*); typedef int(*set_fn)(void*,int,int*);
typedef int(*proc_fn)(void*,int16_t*,int,int16_t*,int,int16_t**,int16_t**,int*);

static int unpack(const uint32_t* w,int nw,int off,int16_t* mic4,int16_t* ref2,int maxf){
    int nf=0;
    for(int g=0;(g+1)*12+off<=nw && nf<maxf;g++){
        int16_t m[4]={0,0,0,0},r[2]={0,0};
        for(int i=0;i<12;i++){ uint32_t v=w[g*12+i+off]; int tag=(v>>8)&0xff; int16_t s=(int16_t)(v>>16);
            switch(tag){case 0x00:m[0]=s;break;case 0x10:m[1]=s;break;case 0x80:m[2]=s;break;
                case 0x90:m[3]=s;break;case 0x50:r[0]=s;break;case 0x40:r[1]=s;break;} }
        for(int k=0;k<4;k++) mic4[nf*4+k]=m[k];
        ref2[nf*2]=r[0]; ref2[nf*2+1]=r[1]; nf++;
    }
    return nf;
}
static double runaec(void* h,void* p,init_fn init,set_fn set,proc_fn proc,int16_t* mic4,int16_t* ref2,int nf,int aec){
    p=init("/system/usr/uni_4mic_config/"); int v=aec; set(p,10,&v);
    int16_t*out=NULL,*ov=NULL; double es=0; long ec=0;
    for(int f=0;(f+1)*256<=nf;f++){ int ol=0;
        if(proc(p,mic4+(size_t)f*256*4,256,ref2+(size_t)f*256*2,1,&out,&ov,&ol)) continue;
        if(!out||ol<=0) continue;
        if(f>nf/256/3){ double e=rms16(out,ol); es+=e*e*ol; ec+=ol; } }
    return ec?sqrt(es/ec):0;
}
int main(void){
    void* t=dlopen("/system/lib/libtinyalsa.so",RTLD_NOW);
    pcm_open=dlsym(t,"pcm_open");pcm_is_ready=dlsym(t,"pcm_is_ready");pcm_get_error=dlsym(t,"pcm_get_error");
    pcm_read=dlsym(t,"pcm_read");pcm_write=dlsym(t,"pcm_write");pcm_close=dlsym(t,"pcm_close");
    unsigned ccfg[9]={2,96000,2048,8,1,8,0x4000,8,1};
    struct pcm* cap=pcm_open(1,0,PCM_IN,ccfg);
    if(!cap||!pcm_is_ready(cap)){printf("card1 fail: %s\n",cap?pcm_get_error(cap):"null");return 3;}
    unsigned pcfg[9]={2,48000,1024,4,0,1024,8192,0,0};
    struct pcm* pb=pcm_open(2,0,PCM_OUT,pcfg);
    printf("card1 ok; card2 %s\n",(pb&&pcm_is_ready(pb))?"ok":(pb?pcm_get_error(pb):"null"));
    pthread_t th; if(pb&&pcm_is_ready(pb))pthread_create(&th,NULL,play_thread,pb);
    const int SECONDS=6, per=2048*2, nbytes=per*4, nread=(96000/per)*SECONDS;
    uint32_t* all=malloc((size_t)nbytes*(nread+4)); int total=0;
    for(int i=0;i<nread;i++){ if(pcm_read(cap,&all[total/4],nbytes)==0) total+=nbytes; }
    g_play=0; if(pb)pthread_join(th,NULL);
    printf("captured %d bytes\n",total);
    int fd=open("/data/local/tmp/cap.raw",O_WRONLY|O_CREAT|O_TRUNC,0644); if(fd>=0){write(fd,all,total);close(fd);}
    void* h=dlopen("/system/lib/libUniMicArray.so",RTLD_NOW);
    init_fn init=dlsym(h,"Unisound_MicArray_Init");set_fn set=dlsym(h,"Unisound_MicArray_Set");proc_fn proc=dlsym(h,"Unisound_MicArray_Process");
    const int MAXF=total/48; int16_t* mic4=malloc((size_t)MAXF*8); int16_t* ref2=malloc((size_t)MAXF*4);
    printf("offset  frames  mic_rms ref_rms  off_rms  on_rms  ERLE_dB\n");
    for(int off=0;off<12;off++){
        int nf=unpack(all,total/4,off,mic4,ref2,MAXF);
        double o0=runaec(h,NULL,init,set,proc,mic4,ref2,nf,0);
        double o1=runaec(h,NULL,init,set,proc,mic4,ref2,nf,1);
        printf("  %2d   %6d  %7.1f %7.1f  %7.1f %7.1f  %6.1f\n",off,nf,
               rms16(mic4,(size_t)nf*4),rms16(ref2,(size_t)nf*2),o0,o1,o1>0?20*log10(o0/o1):0);
    }
    pcm_close(cap); if(pb)pcm_close(pb);
    return 0;
}
