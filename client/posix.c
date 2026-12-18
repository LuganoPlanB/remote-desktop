/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _GNU_SOURCE
#include "transport.h"
#include "ssh.h"
#include "../common/protocol.h"
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/wait.h>
#include <sys/prctl.h>
#include <unistd.h>

static volatile sig_atomic_t interrupted;
static bool remote_viewer;
static void interrupt(int n) { (void)n; interrupted=1; }
static void shield_transport(void) {
    /* Keep OpenSSH in the foreground for terminal prompts. OpenSSH 9.6
     * unblocks SIGINT in its event loop but honors inherited SIG_IGN.
     * The viewer handles the interrupt and waits for quit confirmation. */
    if (!remote_viewer) setpgid(0,0);
    if (signal(SIGINT,SIG_IGN)==SIG_ERR) _exit(1);
}
static pid_t launch(const char *relay,char **args,int pipes[2]) {
    int up[2],down[2];
    if (pipe2(up,O_CLOEXEC)) return -1;
    if (pipe2(down,O_CLOEXEC)) { close(up[0]);close(up[1]);return -1; }
    pid_t parent=getpid(),pid=fork();
    if (!pid) {
        if(prctl(PR_SET_PDEATHSIG,SIGTERM) || getppid()!=parent) _exit(1);
        /* Terminal signals belong to the client until its explicit quit is sent. */
        shield_transport();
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
struct transport { pid_t pid; int fd[2]; bool reaped; };
bool transport_interrupted(void) { return interrupted!=0; }
bool transport_exited(struct transport *t, int *code) {
    int status;
    if (waitpid(t->pid,&status,WNOHANG)!=t->pid) return false;
    t->reaped=true;
    *code=WIFEXITED(status)?WEXITSTATUS(status):WR_ERROR;
    return true;
}
int transport_step(struct transport *t, unsigned char *queue, size_t *used,
                   unsigned char *bytes, size_t capacity, bool *eof) {
    struct pollfd p[2]={{*eof?-1:t->fd[0],POLLIN,0},{*used?t->fd[1]:-1,POLLOUT,0}};
    int n=poll(p,2,8);
    if (n<0) return errno==EINTR?0:-1;
    if (p[1].revents&POLLOUT) {
        ssize_t count=write(t->fd[1],queue,*used);
        if (count>0) { *used-=(size_t)count;memmove(queue,queue+count,*used); }
        else if (count<0 && errno!=EINTR && errno!=EAGAIN) return -1;
    }
    if (p[1].revents&(POLLERR|POLLHUP|POLLNVAL)) return -1;
    if (p[0].revents&(POLLIN|POLLHUP)) {
        ssize_t count=read(t->fd[0],bytes,capacity);
        if (!count) *eof=true;
        if (count<0 && (errno==EINTR || errno==EAGAIN)) return 0;
        return (int)count;
    }
    return 0;
}
int main(int argc, char **argv) {
    if (argc>1 && !strcmp(argv[1],"--ssh-relay")) return ssh_relay(argc-2,argv+2);
    return client_main(argc,argv);
}
int run_command(const char *relay, const char *config, const char *target,
                const char *verb, int argc, char **argv) {
    int i=0;
    char **args=calloc((size_t)argc+8,sizeof(char *));if (!args) return WR_ERROR;
    int j=0;
    if(!relay) {
        relay="/proc/self/exe";remote_viewer=true;
        args[j++]=(char *)relay;args[j++]="--ssh-relay";args[j++]=(char *)config;args[j++]=(char *)target;
    } else args[j++]=(char *)relay;
    args[j++]=(char *)verb;while (i<argc) args[j++]=argv[i++];
    struct sigaction sa={.sa_handler=interrupt};sigemptyset(&sa.sa_mask);sigaction(SIGINT,&sa,NULL);
    signal(SIGPIPE,SIG_IGN);
    if (!strcmp(verb,"connect") || !strcmp(verb,"attach")) {
        struct transport t={0};
        t.pid=launch(relay,args,t.fd);free(args);
        if (t.pid<0) return WR_ERROR;
        int code=viewer(&t,remote_viewer);
        close(t.fd[0]);close(t.fd[1]);
        if (!t.reaped) {
            kill(t.pid,SIGTERM);
            for (int tries=0;tries<50;tries++) {
                if (waitpid(t.pid,NULL,WNOHANG)==t.pid) return code;
                usleep(10000);
            }
            kill(t.pid,SIGKILL);waitpid(t.pid,NULL,0);
        }
        return code;
    }
    /* No SDL initialization for management. Preserve stdout, stderr and status. */
    pid_t parent=getpid(),pid=fork();
    if (!pid) { if(prctl(PR_SET_PDEATHSIG,SIGTERM) || getppid()!=parent) _exit(1);shield_transport();execvp(relay,args);perror("relay exec");_exit(WR_ERROR); }
    free(args);if (pid<0) return WR_ERROR;
    int status;bool cancelled=false;
    while (waitpid(pid,&status,0)<0) {
        if(errno!=EINTR) return WR_ERROR;
        if(interrupted && !cancelled) {kill(pid,SIGTERM);cancelled=true;}
    }
    int code=cancelled?WR_INTERRUPTED:WIFEXITED(status)?WEXITSTATUS(status):WR_ERROR;
    if(cancelled) fprintf(stderr,"command interrupted; desktop state uncertain\n");
    return code;
}
