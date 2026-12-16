#define _GNU_SOURCE
#include "frontend.h"
#include "decoder.h"
#include "input.h"
#include "../common/protocol.h"
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/wait.h>
#include <unistd.h>

static volatile sig_atomic_t interrupted;
static void interrupt(int n) { (void)n; interrupted=1; }
struct channel { unsigned char instance[16],lease[16],queue[65536]; size_t used; bool failed; };
static void record(struct channel *c,unsigned type,const void *bytes,size_t size) {
    if (size>sizeof(c->queue)-WR_HEADER || c->used>sizeof(c->queue)-WR_HEADER-size) { c->failed=true;return; }
    wr_header(c->queue+c->used,type,(unsigned)size,c->instance,c->lease); c->used+=WR_HEADER;
    if (size) memcpy(c->queue+c->used,bytes,size);
    c->used+=size;
}
static void reply(void *data,const void *bytes,size_t size) { record(data,WR_VT_REPLY,bytes,size); }
static void input(void *data,unsigned kind,unsigned first,unsigned second) {
    unsigned char body[12];wr_put(body,kind);wr_put(body+4,first);wr_put(body+8,second);
    record(data,WR_INPUT,body,sizeof(body));
}
static void usage(void) {
    puts("usage: ssh-wayremote [--relay PATH] [connect|start|attach|status|exec|stop] TARGET [-- PROGRAM ARG...]\n"
         "TARGET is local in this build. --relay injects an executable transport (argv, no shell).\n"
         "Default connect starts or attaches; start is detached; attach never creates.\n"
         "Default application: foot. exec opens an additional application. status and start are headless.\n"
         "Close / Ctrl+Shift+D: detach. Ctrl+Shift+Q / terminal SIGINT: stop desktop.\n"
         "Exit: 0 success, 1 error, 2 usage, 3 absent, 4 busy, 5 stale, 6 protocol, 7 timeout, 8 uncertain stop.");
}
static pid_t launch(const char *relay,char **args,int pipes[2]) {
    int up[2],down[2];
    if (pipe2(up,O_CLOEXEC)) return -1;
    if (pipe2(down,O_CLOEXEC)) { close(up[0]);close(up[1]);return -1; }
    pid_t pid=fork();
    if (!pid) {
        /* Terminal signals belong to the client until its explicit quit is sent. */
        setpgid(0,0); signal(SIGINT,SIG_IGN);
        setenv("SSH_WAYREMOTE_CONFIRM_EXIT","1",1);
        if (dup2(up[0],0)<0 || dup2(down[1],1)<0) _exit(1);
        close(up[0]);close(up[1]);close(down[0]);close(down[1]);
        execvp(relay,args);perror("relay exec");_exit(1);
    }
    close(up[0]);close(down[1]);
    if (pid<0) { close(up[1]);close(down[0]);return -1; }
    pipes[0]=down[0];pipes[1]=up[1];
    fcntl(pipes[0],F_SETFL,O_NONBLOCK);fcntl(pipes[1],F_SETFL,O_NONBLOCK);
    return pid;
}
static int viewer(pid_t pid,int fd[2]) {
    struct frontend f={0}; struct channel c={0}; struct decoder *d=NULL;
    struct input_state keys={0};
    int result=WR_ERROR,status=0,action=0; bool reaped=false,eof=false,ready=false,quit_written=false,redraw=true;
    unsigned shown=0;Uint64 ping=0,paint=0,eof_deadline=0;
    char greeting[200];size_t used=0; Uint64 deadline=SDL_GetTicks()+5000, end=0;
    d=decoder_create(1280,720,160,45,reply,&c); if (!d) goto cleanup;
    for (;;) {
        SDL_Event event; unsigned budget=0;
        while (budget++<128 && SDL_PollEvent(&event)) {
            redraw=true;int a=frontend_event(&f,&event);
            if (ready && !action) input_event(&keys,&f,&event,a!=0,input,&c);
            if (a && !action) action=a;
        }
        if (interrupted && !action) action=2;
        if (action && !end) {
            /* Keep an already partial record intact; bound pending replies. */
            if (ready) record(&c,action==2?WR_QUIT:WR_DETACH,NULL,0);
            end=SDL_GetTicks()+(action==2?6000:1200);
            SDL_HideWindow(f.window);
        }
        if (c.failed) { result=WR_PROTOCOL;break; }
        if (!reaped) { pid_t p=waitpid(pid,&status,WNOHANG);if (p==pid) reaped=true; }
        if (reaped && eof) {
            if (action) result=WIFEXITED(status)?WEXITSTATUS(status):WR_ERROR;
            else result=!ready && WIFEXITED(status) && WEXITSTATUS(status)?WEXITSTATUS(status):WR_ERROR;
            if (action==2) result=result==WR_STOP_CONFIRMED_EXIT && quit_written?WR_OK:WR_INTERRUPTED;
            break;
        }
        if ((end && SDL_GetTicks()>=end) || (!ready && SDL_GetTicks()>=deadline)) {
            result=action==2?WR_INTERRUPTED:action==1?WR_OK:WR_TIMEOUT;break;
        }
        if (eof_deadline && SDL_GetTicks()>=eof_deadline) { result=action==2?WR_INTERRUPTED:WR_ERROR;break; }
        if (ready && !action && SDL_GetTicks()>=ping) { record(&c,WR_PING,NULL,0);ping=SDL_GetTicks()+500; }
        struct pollfd p[2]={{eof?-1:fd[0],POLLIN,0},{c.used?fd[1]:-1,POLLOUT,0}};
        int n=poll(p,2,8); if (n<0 && errno!=EINTR) break;
        if (p[1].revents&POLLOUT) {
            ssize_t count=write(fd[1],c.queue,c.used);
            if (count>0) { c.used-=(size_t)count;memmove(c.queue,c.queue+count,c.used);if (!c.used && action==2 && ready) quit_written=true; }
            else if (count<0 && errno!=EINTR && errno!=EAGAIN) { result=action==2?WR_INTERRUPTED:WR_ERROR;break; }
        }
        if (p[0].revents&(POLLIN|POLLHUP)) {
            unsigned char bytes[16384];ssize_t count=read(fd[0],bytes,sizeof(bytes));
            if (!count && !eof) { eof=true;eof_deadline=SDL_GetTicks()+500; }
            else if (count<0 && errno!=EINTR && errno!=EAGAIN) break;
            else if (count>0) {
                size_t offset=0;
                while (!ready && offset<(size_t)count) {
                    unsigned char ch=bytes[offset++];
                    if (used>=sizeof(greeting)-1 || (ch!='\n' && (ch<32 || ch>126))) { result=WR_PROTOCOL;goto cleanup; }
                    greeting[used++]=(char)ch;
                    if (ch=='\n') {
                        char instance[33],lease[33];int consumed=0;greeting[used]=0;
                        if (sscanf(greeting,"WAYREMOTE/1 attached instance=%32s lease=%32s\n%n",instance,lease,&consumed)!=2 ||
                            consumed!=(int)used || !wr_unhex(c.instance,instance) || !wr_unhex(c.lease,lease)) { result=WR_PROTOCOL;goto cleanup; }
                        ready=true;
                        if (!frontend_open(&f,1280,720)) { fprintf(stderr,"SDL: %s\n",SDL_GetError());goto cleanup; }
                        if (action) record(&c,action==2?WR_QUIT:WR_DETACH,NULL,0);
                    }
                }
                if (!action && offset<(size_t)count && !decoder_feed(d,bytes+offset,(size_t)count-offset)) { result=WR_PROTOCOL;break; }
            }
        }
        if (p[1].revents&(POLLERR|POLLHUP|POLLNVAL)) { result=action==2?WR_INTERRUPTED:WR_ERROR;break; }
        if (ready && !action && SDL_GetTicks()>=paint && (redraw || decoder_frame(d)!=shown)) {
            if (!frontend_draw(&f,decoder_frame(d)?decoder_frame_pixels(d):NULL)) break;
            shown=decoder_frame(d);redraw=false;paint=SDL_GetTicks()+16;
        }
    }
cleanup:
    close(fd[0]);close(fd[1]);
    if (!reaped) { kill(pid,SIGTERM); for (int i=0;i<50;i++) { if (waitpid(pid,&status,WNOHANG)==pid) {reaped=true;break;} usleep(10000); } }
    if (!reaped) { kill(pid,SIGKILL);waitpid(pid,&status,0); }
    decoder_destroy(d);frontend_close(&f);
    if (action==2 && result) { result=WR_INTERRUPTED;fprintf(stderr,"stop uncertain: relay failed or confirmation timed out\n"); }
    else if (result) fprintf(stderr,"viewer transport failed: error=%d (desktop may remain alive)\n",result);
    else if (action==2) fprintf(stderr,"stop confirmed\n");
    return result;
}
int main(int argc,char **argv) {
    const char *relay="ssh-wayremote-host",*verb="connect";int i=1;
    if (argc==2 && !strcmp(argv[1],"--help")) { usage();return 0; }
    if (argc==2 && !strcmp(argv[1],"--version")) { puts("ssh-wayremote 0.1.0 SIXEL+ v1 local");return 0; }
    if (i<argc && !strcmp(argv[i],"--relay")) { if (i+1>=argc) return WR_USAGE;relay=argv[i+1];i+=2; }
    if (i<argc && (!strcmp(argv[i],"connect") || !strcmp(argv[i],"start") || !strcmp(argv[i],"attach") || !strcmp(argv[i],"status") || !strcmp(argv[i],"exec") || !strcmp(argv[i],"stop"))) verb=argv[i++];
    if (i>=argc || strcmp(argv[i++],"local")) { usage();return WR_USAGE; }
    bool app=!strcmp(verb,"connect") || !strcmp(verb,"start") || !strcmp(verb,"exec");
    if ((i<argc && (!app || strcmp(argv[i],"--") || i+1==argc)) || (!strcmp(verb,"exec") && i==argc)) { usage();return WR_USAGE; }
    char **args=calloc((size_t)argc+3,sizeof(char *));if (!args) return WR_ERROR;
    args[0]=(char *)relay;args[1]=(char *)verb;int j=2;while (i<argc) args[j++]=argv[i++];
    struct sigaction sa={.sa_handler=interrupt};sigemptyset(&sa.sa_mask);sigaction(SIGINT,&sa,NULL);
    signal(SIGPIPE,SIG_IGN);
    if (!strcmp(verb,"connect") || !strcmp(verb,"attach")) {
        int fd[2];pid_t pid=launch(relay,args,fd);free(args);if (pid<0) return WR_ERROR;return viewer(pid,fd);
    }
    /* No SDL initialization for management. Preserve stdout, stderr and status. */
    pid_t pid=fork();
    if (!pid) { setpgid(0,0);signal(SIGINT,SIG_IGN);execvp(relay,args);perror("relay exec");_exit(WR_ERROR); }
    free(args);if (pid<0) return WR_ERROR;
    int status;while (waitpid(pid,&status,0)<0) if (errno!=EINTR) return WR_ERROR;
    int code=WIFEXITED(status)?WEXITSTATUS(status):WR_ERROR;
    if (!strcmp(verb,"stop")) fprintf(stderr,code?"stop uncertain: transport failure\n":"stop confirmed\n");
    return code;
}
