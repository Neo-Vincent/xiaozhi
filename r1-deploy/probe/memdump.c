#include <stdio.h>
#include <stdint.h>
#include <fcntl.h>
#include <unistd.h>
#include <stdlib.h>
#include <errno.h>
#include <sys/ptrace.h>
#include <sys/wait.h>
int main(int argc,char**argv){
    if(argc<5){printf("usage: memdump pid addr len outfile\n");return 1;}
    int pid=atoi(argv[1]);
    unsigned long addr=strtoul(argv[2],0,0); long len=strtol(argv[3],0,0);
    if(ptrace(PTRACE_ATTACH,pid,0,0)!=0){perror("attach");return 2;}
    int st; waitpid(pid,&st,0);
    char p[64]; snprintf(p,sizeof(p),"/proc/%d/mem",pid);
    int fd=open(p,O_RDONLY); if(fd<0){perror("open mem");ptrace(PTRACE_DETACH,pid,0,0);return 2;}
    unsigned char* buf=malloc(len);
    ssize_t r=pread(fd,buf,len,(off_t)addr);
    if(r<0){perror("pread");ptrace(PTRACE_DETACH,pid,0,0);return 2;}
    int of=open(argv[4],O_WRONLY|O_CREAT|O_TRUNC,0644);
    write(of,buf,r); close(of);
    printf("dumped %zd bytes from 0x%lx to %s\n",r,addr,argv[4]);
    ptrace(PTRACE_DETACH,pid,0,0);
    return 0;
}
