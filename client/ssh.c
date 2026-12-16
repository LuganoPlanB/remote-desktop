/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _GNU_SOURCE
#include "ssh.h"
#include "payload.h"
#include "ssh-bootstrap.h"
#include "../common/protocol.h"
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static long long now_ms(void) {
    struct timespec t;clock_gettime(CLOCK_MONOTONIC,&t);
    return (long long)t.tv_sec*1000+t.tv_nsec/1000000;
}
static int io(int fd,void *data,size_t size,bool writing,long long deadline) {
    size_t done=0;
    while(done<size) {
        long long remaining=deadline-now_ms();if(remaining<=0) return 1;
        struct pollfd p={fd,writing?POLLOUT:POLLIN,0};
        int ready=poll(&p,1,(int)remaining);
        if(ready<0 && errno==EINTR) continue;
        if(ready<=0) return 1;
        ssize_t n=writing?write(fd,(char *)data+done,size-done):read(fd,(char *)data+done,size-done);
        if(n>0) done+=(size_t)n;
        else if(n<0 && (errno==EINTR || errno==EAGAIN)) continue;
        else return 1;
    }
    return 0;
}
static int line(int fd,char text[512],long long deadline) {
    for(unsigned i=0;i<511;i++) {
        if(io(fd,text+i,1,false,deadline)) return 1;
        if(text[i]=='\n') {text[i]=0;return 0;}
        if((unsigned char)text[i]<32 || (unsigned char)text[i]>126) return 1;
    }
    return 1;
}
static int put(int fd,const char *s,long long deadline) {return io(fd,(void *)s,strlen(s),true,deadline);}
static int settle(pid_t pid,int *status,bool terminate) {
    if(terminate) kill(pid,SIGTERM);
    long long deadline=now_ms()+2000;
    while(now_ms()<deadline) {
        pid_t done=waitpid(pid,status,WNOHANG);if(done==pid) return 0;
        if(done<0 && errno!=EINTR) return 1;
        poll(NULL,0,10);
    }
    kill(pid,SIGKILL);while(waitpid(pid,status,0)<0 && errno==EINTR) {}
    return 1;
}
static int arguments(int fd,const char *verb,int argc,char **argv,long long deadline) {
    char header[100];snprintf(header,sizeof(header),"SWRARGS/1 %s %d\n",verb,argc);
    if(put(fd,header,deadline)) return 1;
    static const char digits[]="ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    size_t total=4;
    for(int i=0;i<argc;i++) {
        size_t n=strlen(argv[i]);if(n>65528 || total>65532-4-n) return 1;total+=4+n;
        char *encoded=malloc((n+2)/3*4+32);if(!encoded) return 1;
        size_t offset=(size_t)sprintf(encoded,"%zu ",n);
        for(size_t j=0;j<n;j+=3) {
            unsigned x=(unsigned char)argv[i][j]<<16;
            if(j+1<n) x|=(unsigned char)argv[i][j+1]<<8;
            if(j+2<n) x|=(unsigned char)argv[i][j+2];
            encoded[offset++]=digits[x>>18];encoded[offset++]=digits[(x>>12)&63];
            encoded[offset++]=j+1<n?digits[(x>>6)&63]:'=';encoded[offset++]=j+2<n?digits[x&63]:'=';
        }
        encoded[offset++]='\n';encoded[offset]=0;
        int error=put(fd,encoded,deadline);free(encoded);if(error) return 1;
    }
    return 0;
}
static int proxy(pid_t pid,int input,int output,bool interactive) {
    unsigned char up[65536],down[65536];size_t nu=0,nd=0;
    bool eof=!interactive,closed=false,reaped=false;int status=0,result=WR_ERROR;
    int flags=0;
    if(interactive) {
        flags=fcntl(1,F_GETFL);
        if(flags<0 || fcntl(1,F_SETFL,flags|O_NONBLOCK)) {
            close(input);close(output);settle(pid,&status,true);return WR_ERROR;
        }
    }
    while(!closed || nd) {
        if(eof && !nu && input>=0) {close(input);input=-1;}
        struct pollfd p[4]={{!eof && nu<sizeof(up)?0:-1,POLLIN,0},{nu?input:-1,POLLOUT,0},
            {!closed && nd<sizeof(down)?output:-1,POLLIN,0},{nd?1:-1,POLLOUT,0}};
        int n=poll(p,4,100);if(n<0 && errno==EINTR) continue;if(n<0) goto end;
        if(p[0].revents&(POLLIN|POLLHUP)) {ssize_t k=read(0,up+nu,sizeof(up)-nu);if(k>0) nu+=(size_t)k;else if(!k) eof=true;else if(errno!=EINTR && errno!=EAGAIN) goto end;}
        if(p[1].revents&POLLOUT) {ssize_t k=write(input,up,nu);if(k>0){nu-=(size_t)k;memmove(up,up+k,nu);}else if(k<0 && errno!=EINTR && errno!=EAGAIN) goto end;}
        if(p[2].revents&(POLLIN|POLLHUP)) {ssize_t k=read(output,down+nd,sizeof(down)-nd);if(k>0) nd+=(size_t)k;else if(!k) closed=true;else if(errno!=EINTR && errno!=EAGAIN) goto end;}
        if(p[3].revents&POLLOUT) {ssize_t k=write(1,down,nd);if(k>0){nd-=(size_t)k;memmove(down,down+k,nd);}else if(k<0 && errno!=EINTR && errno!=EAGAIN) goto end;}
        if(p[1].revents&(POLLERR|POLLHUP)) {close(input);input=-1;nu=0;eof=true;}
        if(p[3].revents&(POLLERR|POLLHUP|POLLNVAL)) goto end;
        if(!reaped && waitpid(pid,&status,WNOHANG)==pid) reaped=true;
    }
    if(!reaped) {int error=settle(pid,&status,false);reaped=true;if(error) goto end;}
    result=WIFEXITED(status)?WEXITSTATUS(status):WR_ERROR;
end:
    if(interactive) fcntl(1,F_SETFL,flags);
    if(input>=0) close(input);
    close(output);
    if(!reaped) settle(pid,&status,true);
    if(result==255) {fprintf(stderr,"SSH transport failed; command completion uncertain\n");result=WR_ERROR;}
    return result;
}

int ssh_relay(int argc,char **argv) {
    /* Internal argv: config-or-empty target verb [-- app args...]. */
    if(argc<3 || !*argv[1] || argv[1][0]=='-') return WR_USAGE;
    char *config=argv[0],*target=argv[1],*verb=argv[2];int count=argc-3;char **app=argv+3;
    if((!strcmp(verb,"connect") || !strcmp(verb,"attach")) && isatty(1)) {
        fprintf(stderr,"internal SSH relay requires a pipe to the viewer\n");return WR_USAGE;
    }
    if(count) {if(strcmp(app[0],"--")) return WR_USAGE;app++;count--;}
    if(count>WR_MAX_ARGC) return WR_USAGE;
    int up[2],down[2];if(pipe2(up,O_CLOEXEC)) return WR_ERROR;
    if(pipe2(down,O_CLOEXEC)) {close(up[0]);close(up[1]);return WR_ERROR;}
    pid_t parent=getpid(),pid=fork();
    if(!pid) {
        if(prctl(PR_SET_PDEATHSIG,SIGTERM) || getppid()!=parent) _exit(1);
        if(dup2(up[0],0)<0 || dup2(down[1],1)<0) _exit(1);
        close(up[0]);close(up[1]);close(down[0]);close(down[1]);
        if(*config) execlp("ssh","ssh","-T","-oConnectTimeout=10","-oServerAliveInterval=5","-oServerAliveCountMax=2","-F",config,"--",target,ssh_bootstrap,(char *)NULL);
        else execlp("ssh","ssh","-T","-oConnectTimeout=10","-oServerAliveInterval=5","-oServerAliveCountMax=2","--",target,ssh_bootstrap,(char *)NULL);
        perror("ssh");_exit(WR_ERROR);
    }
    close(up[0]);close(down[1]);if(pid<0){close(up[1]);close(down[0]);return WR_ERROR;}
    fcntl(up[1],F_SETFL,O_NONBLOCK);fcntl(down[0],F_SETFL,O_NONBLOCK);
    long long deadline=now_ms()+40000;char response[512];unsigned noise=0;unsigned char *payload=NULL;size_t size;const char *digest;
    do {
        if(line(down[0],response,deadline)) goto fail;
        if(!strncmp(response,"SWRBOOT/",8)) break;
        noise+=(unsigned)strlen(response)+1;if(noise>4096) goto fail;
        fprintf(stderr,"remote startup: %s\n",response);
    } while(1);
    if(strcmp(response,"SWRBOOT/1 Linux x86_64")) {fprintf(stderr,"unsupported remote platform: %s\n",response);goto fail;}
    if(payload_unpack(&payload,&size,&digest)) goto fail;
    char header[128];snprintf(header,sizeof(header),"SWRPAYLOAD/1 %s %zu\n",digest,size);
    if(put(up[1],header,deadline) || line(down[0],response,deadline)) goto fail;
    if(!strcmp(response,"SWRBOOT/1 upload")) {
        if(io(up[1],payload,size,true,deadline)) goto fail;
    } else if(strcmp(response,"SWRBOOT/1 cached")) goto fail;
    free(payload);payload=NULL;
    if(line(down[0],response,deadline) || strcmp(response,"SWRBOOT/1 staged") ||
       arguments(up[1],verb,count,app,deadline) || line(down[0],response,deadline) || strcmp(response,"SWRBOOT/1 run")) goto fail;
    return proxy(pid,up[1],down[0],!strcmp(verb,"connect") || !strcmp(verb,"attach"));
fail:
    free(payload);close(up[1]);close(down[0]);int status;settle(pid,&status,true);
    fprintf(stderr,"SSH setup/confirmation failed; desktop state may be uncertain\n");return WR_ERROR;
}
