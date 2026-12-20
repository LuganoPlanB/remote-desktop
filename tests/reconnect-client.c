/* Copyright (C) 2026-2027 Denis Roio, Plan-B foundation
 * SPDX-License-Identifier: GPL-3.0-or-later */
/* Reuse the project's original input fixture and add an autonomous counter. */
#define main windows_fixture_main
#include "windows-client.c"
#undef main
#include <poll.h>
#include <time.h>

int main(int argc, char **argv) {
    if (argc != 4) return 2;
    struct client c={.width=320,.height=140,.color=1,.font=atoi(argv[3]),.input_mode=true};
    if (c.font != 1 && c.font != 2) return 2;
    c.log=fopen(argv[1],"w");if (!c.log) return 2;
    setvbuf(c.log,NULL,_IOLBF,0);
    fprintf(c.log,"IDENTITY pid=%ld nonce=%s\n",(long)getpid(),argv[2]);
    c.display=wl_display_connect(NULL);if (!c.display) return 1;
    struct wl_registry *registry=wl_display_get_registry(c.display);
    wl_registry_add_listener(registry,&registry_listener,&c);
    if (wl_display_roundtrip(c.display)<0 || !c.compositor || !c.shm || !c.shell || !c.seat) return 1;
    c.surface=wl_compositor_create_surface(c.compositor);
    c.xdg=xdg_wm_base_get_xdg_surface(c.shell,c.surface);
    xdg_surface_add_listener(c.xdg,&windows_surface_listener,&c);
    c.top=xdg_surface_get_toplevel(c.xdg);
    xdg_toplevel_add_listener(c.top,&top_listener,&c);
    xdg_toplevel_set_title(c.top,"reconnect-counter");wl_surface_commit(c.surface);
    unsigned generation=0;
    while (!c.done) {
        if (wl_display_dispatch_pending(c.display)<0 || wl_display_flush(c.display)<0) break;
        struct pollfd fd={.fd=wl_display_get_fd(c.display),.events=POLLIN};
        int ready=poll(&fd,1,100);
        if (ready<0 || (ready && wl_display_dispatch(c.display)<0)) break;
        if (c.configured) {
            /* The bitmap A alternates primaries; generation is independently logged. */
            c.color=(++generation % 2)+1;
            paint(&c,c.surface,c.width,c.height,false);
            fprintf(c.log,"FRAME generation=%u input=%u nonce=%s\n",generation,c.counter,argv[2]);
        }
    }
    wl_display_disconnect(c.display);fclose(c.log);
    return c.done ? 0 : 4;
}
