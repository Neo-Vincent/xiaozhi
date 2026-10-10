#include <stdio.h>
#include <stdint.h>
#include <fcntl.h>
#include <unistd.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <sys/ptrace.h>
#include <sys/wait.h>

int main(int argc, char** argv){
    if(argc<3){printf("usage: memread pid addr [addr...]\n");return 1;}
    int pid=atoi(argv[1]);
    if(ptrace(PTRACE_ATTACH,pid,0,0)!=0){perror("ptrace attach");return 2;}
    int st; waitpid(pid,&st,0);
    char path[64]; snprintf(path,sizeof(path),"/proc/%d/mem",pid);
    int fd=open(path,O_RDONLY);
    if(fd<0){perror("open mem");ptrace(PTRACE_DETACH,pid,0,0);return 2;}
    for(int i=2;i<argc;i++){
        unsigned long a=strtoul(argv[i],0,0); uint32_t v=0;
        ssize_t r=pread(fd,&v,4,(off_t)a);
        if(r!=4){printf("0x%08lx : fail errno=%d\n",a,errno);continue;}
        printf("0x%08lx = 0x%08x (%u)\n",a,v,v);
    }
    close(fd);
    ptrace(PTRACE_DETACH,pid,0,0);
    return 0;
}
