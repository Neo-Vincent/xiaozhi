// capture-only ambient/echo level check on card1 (no playback of our own).
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <dlfcn.h>
#include <math.h>
struct pcm;
#define PCM_IN 0x10000000u
static struct pcm*(*pcm_open)(unsigned,unsigned,unsigned,void*);
static int(*pcm_is_ready)(struct pcm*);static const char*(*pcm_get_error)(struct pcm*);
static int(*pcm_read)(struct pcm*,void*,unsigned);static int(*pcm_close)(struct pcm*);
static double rms16(const int16_t*x,int n){double s=0;for(int i=0;i<n;i++)s+=(double)x[i]*x[i];return n?sqrt(s/n):0;}
int main(void){
    void*t=dlopen("/system/lib/libtinyalsa.so",RTLD_NOW);
    pcm_open=dlsym(t,"pcm_open");pcm_is_ready=dlsym(t,"pcm_is_ready");pcm_get_error=dlsym(t,"pcm_get_error");
    pcm_read=dlsym(t,"pcm_read");pcm_close=dlsym(t,"pcm_close");
    unsigned ccfg[9]={2,96000,2048,8,1,8,0x4000,8,1};
    struct pcm*cap=pcm_open(1,0,PCM_IN,ccfg);
    if(!cap||!pcm_is_ready(cap)){printf("card1 fail:%s\n",cap?pcm_get_error(cap):"null");return 3;}
    const int per=2048*2,nbytes=per*4,nread=(96000/per)*6;
    uint32_t*all=malloc((size_t)nbytes*(nread+4));int total=0;
    for(int i=0;i<nread;i++){if(pcm_read(cap,&all[total/4],nbytes)==0)total+=nbytes;}
    int nf=total/48; int16_t*mic4=malloc((size_t)nf*8);
    int g=0; for(int k=0;(k+1)*12<=total/4&&g<nf;k++){int16_t m[4]={0,0,0,0};
        for(int i=0;i<12;i++){uint32_t v=all[k*12+i];int tag=(v>>8)&0xff;int16_t s=(int16_t)(v>>16);
            switch(tag){case 0:m[0]=s;break;case 0x10:m[1]=s;break;case 0x80:m[2]=s;break;case 0x90:m[3]=s;break;}}
        for(int j=0;j<4;j++)mic4[g*4+j]=m[j]; g++;}
    printf("ambient (no playback): nf=%d  ", g);
    for(int c=0;c<4;c++){double s=0;for(int k=0;k<g;k++){double v=mic4[(size_t)k*4+c];s+=v*v;}printf("mic%d=%.1f ",c,sqrt(s/g));}
    printf("(overall %.1f)\n", rms16(mic4,(size_t)g*4));
    pcm_close(cap);return 0;
}
