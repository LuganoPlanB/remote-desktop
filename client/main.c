/* Copyright (C) 2026-2027 Denis Roio, Plan-B foundation
 * SPDX-License-Identifier: GPL-3.0-or-later */
#define _GNU_SOURCE
#include "frontend.h"
#include "decoder.h"
#include "input.h"
#include "payload.h"
#include "../common/protocol.h"
#include "../common/input.h"
#include "transport.h"
#include <stdio.h>
#include <stdlib.h>

struct channel { unsigned char instance[16],lease[16],queue[65536]; size_t used; bool failed,motion_tail; };
static void record(struct channel *c,unsigned type,const void *bytes,size_t size) {
    if (size>sizeof(c->queue)-WR_HEADER || c->used>sizeof(c->queue)-WR_HEADER-size) { c->failed=true;return; }
    c->motion_tail=false;
    wr_header(c->queue+c->used,type,(unsigned)size,c->instance,c->lease); c->used+=WR_HEADER;
    if (size) memcpy(c->queue+c->used,bytes,size);
    c->used+=size;
}
static void reply(void *data,const void *bytes,size_t size) { record(data,WR_VT_REPLY,bytes,size); }
static void input(void *data,unsigned kind,unsigned first,unsigned second) {
    unsigned char body[12];wr_put(body,kind);wr_put(body+4,first);wr_put(body+8,second);
    struct channel *c=data;
    /* Only the last complete, unsent motion can be replaced. A button, key,
     * wheel, ACK or partial write always preserves the preceding position. */
    if (kind==WR_MOTION && c->motion_tail && c->used>=WR_HEADER+sizeof(body)) {
        memcpy(c->queue+c->used-sizeof(body),body,sizeof(body));
        return;
    }
    record(c,WR_INPUT,body,sizeof(body));
    c->motion_tail=kind==WR_MOTION;
}
static void usage(void) {
    puts("usage: plan-b-remote [--ssh-config FILE] [COMMAND] TARGET [-- PROGRAM ARG...]\n"
         "       plan-b-remote --help | --version | --payload-info | --extract-host NEW_PATH [OS CPU]\n"
         "\n"
         "Use an OpenSSH destination such as user@host or a host alias.\n"
         "  connect  Open the desktop. Create it if needed. This is the default.\n"
         "  start    Start a desktop without opening the viewer.\n"
         "  attach   Open the viewer only if the desktop is running.\n"
         "  status   Show the desktop state.\n"
         "  exec     Open another application on the desktop.\n"
         "  stop     Close all applications and end the session.\n"
         "\n"
         "The first application defaults to Foot. To add a window, run\n"
         "  plan-b-remote exec user@host -- foot\n"
         "Close the viewer or press Ctrl+Shift+D to detach. Ctrl+Shift+Q stops the desktop.\n"
         "Alt+Space opens the window menu. Alt+left drag moves and Alt+right drag resizes.\n"
         "For a local relay, use --relay PATH before the command and local as TARGET.\n"
         "Exit codes: 0 success, 1 error, 2 usage, 3 absent, 4 busy, 5 stale, 6 protocol, 7 timeout, 8 uncertain stop.");
}
int viewer(struct transport *t, bool remote_viewer) {
    struct frontend f={0}; struct channel c={0}; struct decoder *d=NULL;
    struct input_state keys={0};
    int result=WR_ERROR,status=0,action=0; bool reaped=false,eof=false,ready=false,quit_written=false,redraw=true;
    unsigned shown=0;Uint64 ping=0,paint=0,eof_deadline=0;
    char greeting[200];size_t used=0; Uint64 deadline=SDL_GetTicks()+(remote_viewer?45000:5000), end=0;
    d=decoder_create(1280,720,160,45,reply,&c); if (!d) goto cleanup;
    for (;;) {
        SDL_Event event; unsigned budget=0;
        while (budget++<128 && SDL_PollEvent(&event)) {
            if (event.type==SDL_EVENT_WINDOW_EXPOSED || event.type==SDL_EVENT_WINDOW_SHOWN ||
                event.type==SDL_EVENT_WINDOW_RESTORED || event.type==SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED ||
                event.type==SDL_EVENT_WINDOW_RESIZED || event.type==SDL_EVENT_RENDER_TARGETS_RESET)
                redraw=true;
            int a=frontend_event(&f,&event);
            if (ready && !action) input_event(&keys,&f,&event,a!=0,input,&c);
            if (a && !action) action=a;
        }
        if (transport_interrupted() && !action) action=2;
        if (action && !end) {
            /* Keep an already partial record intact; bound pending replies. */
            if (ready) record(&c,action==2?WR_QUIT:WR_DETACH,NULL,0);
            end=SDL_GetTicks()+(action==2?6000:1200);
            SDL_HideWindow(f.window);
        }
        if (c.failed) { result=WR_PROTOCOL;break; }
        if (!reaped) reaped=transport_exited(t,&status);
        if (reaped && eof) {
            result=action || (!ready && status)?status:WR_ERROR;
            if (action==2) result=result==WR_STOP_CONFIRMED_EXIT && quit_written?WR_OK:WR_INTERRUPTED;
            break;
        }
        if ((end && SDL_GetTicks()>=end) || (!ready && SDL_GetTicks()>=deadline)) {
            result=action==2?WR_INTERRUPTED:action==1?WR_OK:WR_TIMEOUT;break;
        }
        if (eof_deadline && SDL_GetTicks()>=eof_deadline) { result=action==2?WR_INTERRUPTED:WR_ERROR;break; }
        if (ready && !action && SDL_GetTicks()>=ping) { record(&c,WR_PING,NULL,0);ping=SDL_GetTicks()+500; }
        unsigned char bytes[16384];
        bool was_eof=eof;
        int count=transport_step(t,c.queue,&c.used,bytes,sizeof(bytes),&eof);
        if (count<0) break;
        if (!c.used && action==2 && ready) quit_written=true;
        if (!was_eof && eof) eof_deadline=SDL_GetTicks()+500;
        if (count>0) {
            size_t offset=0;
            while (!ready && offset<(size_t)count) {
                unsigned char ch=bytes[offset++];
                if (used>=sizeof(greeting)-1 || (ch!='\n' && (ch<32 || ch>126))) { result=WR_PROTOCOL;goto cleanup; }
                greeting[used++]=(char)ch;
                if (ch=='\n') {
                    char instance[33],lease[33];int consumed=0;greeting[used]=0;
                    if (sscanf(greeting,"PLAN-B-REMOTE/1 attached instance=%32s lease=%32s\n%n",instance,lease,&consumed)!=2 ||
                        consumed!=(int)used || !wr_unhex(c.instance,instance) || !wr_unhex(c.lease,lease)) { result=WR_PROTOCOL;goto cleanup; }
                    ready=true;
                    if (!frontend_open(&f,1280,720)) { fprintf(stderr,"SDL: %s\n",SDL_GetError());goto cleanup; }
                    if (action) record(&c,action==2?WR_QUIT:WR_DETACH,NULL,0);
                }
            }
            if (!action && offset<(size_t)count && !decoder_feed(d,bytes+offset,(size_t)count-offset)) { result=WR_PROTOCOL;break; }
        }
        if (ready && !f.local_cursor && decoder_local_cursor(d)) {
            f.local_cursor=true;
            SDL_ShowCursor();
        }
        if (ready && !action && SDL_GetTicks()>=paint && (redraw || decoder_frame(d)!=shown)) {
            if (!frontend_draw(&f,decoder_frame(d)?decoder_frame_pixels(d):NULL)) break;
            shown=decoder_frame(d);redraw=false;paint=SDL_GetTicks()+16;
        }
    }
cleanup:
    decoder_destroy(d);frontend_close(&f);
    if (action==2 && result) { result=WR_INTERRUPTED;fprintf(stderr,"stop uncertain: relay failed or confirmation timed out\n"); }
    else if (result) fprintf(stderr,"viewer transport failed: error=%d (desktop may remain alive)\n",result);
    else if (action==2) fprintf(stderr,"stop confirmed\n");
    return result;
}
int client_main(int argc,char **argv) {
    if (argc>1 && (!strcmp(argv[1],"--payload-info") || !strcmp(argv[1],"--extract-host"))) return payload_cli(argc,argv);
    const char *relay="plan-b-remote-host",*verb="connect",*config="";int i=1;bool injected=false;
    if (argc==2 && !strcmp(argv[1],"--help")) { usage();return 0; }
    if (argc==2 && !strcmp(argv[1],"--version")) { puts("plan-b-remote " WR_VERSION " SIXEL+ v1 host=linux/x86_64 protocol=1\nCopyright (C) 2026-2027 Denis Roio, Plan-B foundation\nGPLv3+ (GNU GPL version 3 or later). No warranty.");return 0; }
    if (i<argc && !strcmp(argv[i],"--relay")) { if (i+1>=argc) return WR_USAGE;relay=argv[i+1];injected=true;i+=2; }
    if (i<argc && !strcmp(argv[i],"--ssh-config")) { if (i+1>=argc) return WR_USAGE;config=argv[i+1];i+=2; }
    if (i<argc && (!strcmp(argv[i],"connect") || !strcmp(argv[i],"start") || !strcmp(argv[i],"attach") || !strcmp(argv[i],"status") || !strcmp(argv[i],"exec") || !strcmp(argv[i],"stop"))) verb=argv[i++];
    if (i>=argc) { usage();return WR_USAGE; }
    const char *target=argv[i++];
    if(injected && strcmp(target,"local")) {usage();return WR_USAGE;}
    if(!injected && (!*target || target[0]=='-')) return WR_USAGE;
    bool app=!strcmp(verb,"connect") || !strcmp(verb,"start") || !strcmp(verb,"exec");
    if ((i<argc && (!app || strcmp(argv[i],"--") || i+1==argc)) || (!strcmp(verb,"exec") && i==argc)) { usage();return WR_USAGE; }
    int code=run_command(injected?relay:NULL,config,target,verb,argc-i,argv+i);
    if (!strcmp(verb,"stop")) fprintf(stderr,code?"stop uncertain: transport failure\n":"stop confirmed\n");
    return code;
}
