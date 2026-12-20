/* Copyright (C) 2026-2027 Denis Roio, Plan-B foundation
 * SPDX-License-Identifier: GPL-3.0-or-later */
#include "../client/frontend.h"
#include "../client/decoder.h"
#include <stdio.h>
#include <stdlib.h>
int main(int argc,char **argv) {
    if(argc!=5)return 2;
    struct frontend f={0};
    if(!frontend_open(&f,atoi(argv[1]),atoi(argv[2])))return 1;
    FILE *in=fopen(argv[3],"rb");struct decoder *d=decoder_create(1280,720,160,45,NULL,NULL);
    if(!in || !d)return 1;
    unsigned char chunk[16384];size_t n;
    while((n=fread(chunk,1,sizeof(chunk),in)))if(!decoder_feed(d,chunk,n))return 1;
    if(ferror(in) || decoder_frame(d)!=1)return 1;
    f.local_cursor=decoder_local_cursor(d);
    const unsigned char *rgb=decoder_frame_pixels(d);
    fclose(in);
    /* Exercise minimized suspension and restored redraw with real SDL events. */
    SDL_MinimizeWindow(f.window);
    SDL_Event e={.type=SDL_EVENT_WINDOW_MINIMIZED};frontend_event(&f,&e);
    if(!f.suspended || !frontend_draw(&f,rgb))return 1;
    SDL_RestoreWindow(f.window);e.type=SDL_EVENT_WINDOW_RESTORED;frontend_event(&f,&e);
    SDL_Delay(50);
    if(f.suspended || !frontend_draw(&f,rgb))return 1;
    SDL_WarpMouseInWindow(f.window,atoi(argv[1])/2,atoi(argv[2])/2);
    SDL_Delay(30);SDL_PumpEvents();
    if(!frontend_draw(&f,rgb) || SDL_CursorVisible()!=f.local_cursor)return 1;
    if(atoi(argv[2])==768) {
        SDL_WarpMouseInWindow(f.window,0,0);SDL_Delay(30);SDL_PumpEvents();
        if(!frontend_draw(&f,rgb) || !SDL_CursorVisible())return 1;
    }
    printf("display_scale=%.1f cursor_image=%s cursor_border=%s\n",SDL_GetWindowDisplayScale(f.window),f.local_cursor?"local":"hidden",atoi(argv[2])==768?"shown":"no-border");
    /* Read the actual rendered target, not the decoder or source texture. */
    SDL_Surface *s=SDL_RenderReadPixels(f.renderer,NULL);
    if(!s || !SDL_SaveBMP(s,argv[4]))return 1;
    SDL_DestroySurface(s);
    e.type=SDL_EVENT_KEY_DOWN;e.key.scancode=SDL_SCANCODE_D;e.key.mod=SDL_KMOD_CTRL|SDL_KMOD_SHIFT;
    if(frontend_event(&f,&e)!=1)return 1;
    e.type=SDL_EVENT_KEY_UP;if(frontend_event(&f,&e))return 1;
    e.type=SDL_EVENT_KEY_DOWN;e.key.scancode=SDL_SCANCODE_Q;if(frontend_event(&f,&e)!=2)return 1;
    e.type=SDL_EVENT_WINDOW_CLOSE_REQUESTED;if(frontend_event(&f,&e)!=1)return 1;
    decoder_destroy(d);frontend_close(&f);return 0;
}
