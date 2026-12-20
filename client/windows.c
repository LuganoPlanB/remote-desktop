/* Copyright (C) 2026-2027 Denis Roio, Plan-B foundation
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Native console transport. Only the fixed bootstrap goes on the SSH command
 * line. Host program arguments use the same framed stdin protocol as on Linux. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <fcntl.h>
#include <io.h>
#include <stdio.h>
#include <stdlib.h>
#include <wchar.h>
#include "transport.h"
#include "ssh.h"
#include "../common/protocol.h"

struct ssh_io { HANDLE input, output; };
struct transport { struct ssh_io io; HANDLE process, job; };
static volatile LONG interrupted;

static BOOL WINAPI on_console(DWORD event) {
    if (event!=CTRL_C_EVENT && event!=CTRL_BREAK_EVENT) return FALSE;
    InterlockedExchange(&interrupted,1);
    return TRUE;
}

bool transport_interrupted(void) {
    return InterlockedCompareExchange(&interrupted,0,0)!=0;
}

wchar_t *windows_string(const char *text) {
    int n=MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,text,-1,NULL,0);
    if (!n) return NULL;
    wchar_t *s=malloc((size_t)n*sizeof(*s));
    if (s && !MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,text,-1,s,n)) {
        free(s);return NULL;
    }
    return s;
}

/* Quote for the Windows argv parser, including empty arguments, embedded
 * quotes, and runs of backslashes before quotes or the closing delimiter. */
static wchar_t *command_line(const char *const *args) {
    size_t size=1;
    for (size_t i=0;args[i];i++) size+=2*strlen(args[i])+3;
    char *text=malloc(size);
    if (!text) return NULL;
    char *out=text;
    for (size_t i=0;args[i];i++) {
        if (i) *out++=' ';
        *out++='"';
        const char *p=args[i];
        while (*p) {
            size_t n=strspn(p,"\\");
            p+=n;
            if (!*p || *p=='"') n*=2;
            memset(out,'\\',n);out+=n;
            if (*p=='"') *out++='\\';
            if (*p) *out++=*p++;
        }
        *out++='"';
    }
    *out=0;
    wchar_t *line=windows_string(text);
    free(text);
    return line;
}

static void drop(HANDLE *h) {
    if (*h && *h!=INVALID_HANDLE_VALUE) CloseHandle(*h);
    *h=NULL;
}

static void finish(struct transport *t) {
    drop(&t->io.input);drop(&t->io.output);
    drop(&t->job); /* KILL_ON_JOB_CLOSE also covers abrupt console termination. */
    if (t->process) WaitForSingleObject(t->process,2000);
    drop(&t->process);
}

static bool launch(struct transport *t, const char *const *args, bool ssh) {
    SECURITY_ATTRIBUTES sa={sizeof(sa),NULL,TRUE};
    STARTUPINFOEXW si={0};
    PROCESS_INFORMATION process={0};
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits={0};
    HANDLE in=NULL,out=NULL,err=NULL;
    SIZE_T size=0;
    bool started=false,initialized=false;
    DWORD mode=PIPE_NOWAIT;
    wchar_t *line=command_line(args),*exe=NULL;
    if (ssh) {
        /* Use PATH explicitly. CreateProcess's default search would also
         * look for an untrusted ssh.exe in the working directory. */
        const wchar_t *path=_wgetenv(L"PATH");
        DWORD n=path?SearchPathW(path,L"ssh.exe",NULL,0,NULL,NULL):0;
        exe=n?malloc(n*sizeof(*exe)):NULL;
        if (!exe || !SearchPathW(path,L"ssh.exe",NULL,n,exe,NULL)) {
            fprintf(stderr,"OpenSSH ssh.exe not found on PATH\n");goto done;
        }
    } else exe=windows_string(args[0]);
    if (!line || !exe) goto done;
    t->job=CreateJobObjectW(NULL,NULL);
    limits.BasicLimitInformation.LimitFlags=JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (!t->job || !SetInformationJobObject(t->job,JobObjectExtendedLimitInformation,&limits,sizeof(limits))) goto done;
    if (!CreatePipe(&in,&t->io.input,&sa,65536) || !CreatePipe(&t->io.output,&out,&sa,65536) ||
        !SetHandleInformation(t->io.input,HANDLE_FLAG_INHERIT,0) ||
        !SetHandleInformation(t->io.output,HANDLE_FLAG_INHERIT,0) ||
        !SetNamedPipeHandleState(t->io.input,&mode,NULL,NULL) ||
        !DuplicateHandle(GetCurrentProcess(),GetStdHandle(STD_ERROR_HANDLE),GetCurrentProcess(),
                         &err,0,TRUE,DUPLICATE_SAME_ACCESS)) goto done;
    si.StartupInfo.cb=sizeof(si);
    si.StartupInfo.dwFlags=STARTF_USESTDHANDLES;
    si.StartupInfo.hStdInput=in;si.StartupInfo.hStdOutput=out;si.StartupInfo.hStdError=err;
    HANDLE handles[]={in,out,err};
    InitializeProcThreadAttributeList(NULL,1,0,&size);
    si.lpAttributeList=malloc(size);
    if (!si.lpAttributeList || !InitializeProcThreadAttributeList(si.lpAttributeList,1,0,&size)) goto done;
    initialized=true;
    if (!UpdateProcThreadAttribute(si.lpAttributeList,0,PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                                   handles,sizeof(handles),NULL,NULL)) goto done;
    if (!CreateProcessW(exe,line,NULL,NULL,TRUE,
                        CREATE_SUSPENDED|CREATE_NEW_PROCESS_GROUP|EXTENDED_STARTUPINFO_PRESENT,
                        NULL,NULL,&si.StartupInfo,&process)) goto done;
    t->process=process.hProcess;
    started=AssignProcessToJobObject(t->job,t->process) && ResumeThread(process.hThread)!=(DWORD)-1;
    if (!started) TerminateProcess(t->process,WR_ERROR);
done:
    if (!started) fprintf(stderr,"cannot start transport (Windows error %lu)\n",GetLastError());
    if (initialized) DeleteProcThreadAttributeList(si.lpAttributeList);
    free(si.lpAttributeList);free(line);free(exe);
    drop(&process.hThread);drop(&in);drop(&out);drop(&err);
    return started;
}

/* Only the parent writes in nonblocking mode. Peek before reading from the
 * sole reader, keeping SDL responsive even if the SSH peer stalls. */
static int transfer(struct ssh_io *io, void *data, size_t size, bool writing, bool *eof) {
    DWORD n=0,available=0;
    if (writing) {
        if (WriteFile(io->input,data,(DWORD)(size>16384?16384:size),&n,NULL)) return (int)n;
    } else if (PeekNamedPipe(io->output,NULL,0,NULL,&available,NULL)) {
        if (!available) return 0;
        if (ReadFile(io->output,data,(DWORD)(size<available?size:available),&n,NULL)) return (int)n;
    }
    if (!writing && GetLastError()==ERROR_BROKEN_PIPE) { *eof=true;return 0; }
    return -1;
}

int ssh_transfer(struct ssh_io *io, void *data, size_t size, bool writing, long long deadline) {
    while (size) {
        if (transport_interrupted() || (long long)GetTickCount64()>=deadline) return 1;
        bool eof=false;
        int n=transfer(io,data,size,writing,&eof);
        if (n<0 || eof) return 1;
        if (!n) { Sleep(1);continue; }
        data=(char *)data+n;size-=(size_t)n;
    }
    return 0;
}

bool transport_exited(struct transport *t, int *status) {
    DWORD code;
    if (WaitForSingleObject(t->process,0)!=WAIT_OBJECT_0) return false;
    *status=GetExitCodeProcess(t->process,&code) && code<255?(int)code:WR_ERROR;
    return true;
}

int transport_step(struct transport *t, unsigned char *queue, size_t *used,
                   unsigned char *bytes, size_t capacity, bool *eof) {
    if (*used) {
        int n=transfer(&t->io,queue,*used,true,eof);
        if (n<0) return -1;
        *used-=(size_t)n;memmove(queue,queue+n,*used);
    }
    int n=*eof?0:transfer(&t->io,bytes,capacity,false,eof);
    if (!n) Sleep(2);
    return n;
}

static int management(struct transport *t) {
    drop(&t->io.input);
    unsigned char buffer[16384];
    bool eof=false;
    int status;
    while (!eof || !transport_exited(t,&status)) {
        if (transport_interrupted()) {
            fprintf(stderr,"command interrupted; desktop state uncertain\n");return WR_INTERRUPTED;
        }
        int n=eof?0:transfer(&t->io,buffer,sizeof(buffer),false,&eof);
        if (n<0 || (n && fwrite(buffer,1,(size_t)n,stdout)!=(size_t)n)) return WR_ERROR;
        if (!n) Sleep(5);
    }
    return status;
}

int run_command(const char *relay, const char *config, const char *target,
                const char *verb, int argc, char **argv) {
    bool view=!strcmp(verb,"connect") || !strcmp(verb,"attach");
    if (argc>WR_MAX_ARGC+1) return WR_USAGE;
    struct transport t={0};
    const char *args[WR_MAX_ARGC+4]={0};
    int i=0;
    if (relay) {
        args[i++]=relay;args[i++]=verb;
        for (int j=0;j<argc;j++) args[i++]=argv[j];
        if (view) SetEnvironmentVariableW(L"PLAN_B_REMOTE_CONFIRM_EXIT",L"1");
    } else {
        args[i++]="ssh.exe";args[i++]="-T";args[i++]="-C";args[i++]="-oConnectTimeout=10";
        args[i++]="-oServerAliveInterval=5";args[i++]="-oServerAliveCountMax=2";
        if (*config) { args[i++]="-F";args[i++]=config; }
        args[i++]="--";args[i++]=target;args[i++]=ssh_command();
    }
    int result=WR_ERROR;
    if (!launch(&t,args,!relay)) goto done;
    if (!relay) {
        result=ssh_setup(&t.io,verb,argc?argc-1:0,argc?argv+1:argv,(long long)GetTickCount64()+40000);
        if (result) {
            if (transport_interrupted()) result=WR_INTERRUPTED;
            goto done;
        }
    }
    result=view?viewer(&t,!relay):management(&t);
done:
    finish(&t);
    return result;
}

int wmain(int argc, wchar_t **wide) {
    char **argv=calloc((size_t)argc+1,sizeof(*argv));
    if (!argv) return WR_ERROR;
    int result=WR_ERROR;
    for (int i=0;i<argc;i++) {
        int n=WideCharToMultiByte(CP_UTF8,WC_ERR_INVALID_CHARS,wide[i],-1,NULL,0,NULL,NULL);
        if (!n || !(argv[i]=malloc((size_t)n)) ||
            !WideCharToMultiByte(CP_UTF8,WC_ERR_INVALID_CHARS,wide[i],-1,argv[i],n,NULL,NULL)) goto done;
    }
    _setmode(_fileno(stdout),_O_BINARY);
    if (!SetConsoleCtrlHandler(on_console,TRUE)) goto done;
    result=client_main(argc,argv);
done:
    for (int i=0;i<argc;i++) free(argv[i]);
    free(argv);
    return result;
}
